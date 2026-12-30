import Darwin
import Foundation

/// Runs the helper which makes this Mac reachable over Tailcat. tailcat/main.go describes its protocol.
@MainActor
final class Tailcat {
    private static let missing = "This build's Tailcat helper is missing or cannot run"

    /// The link, or why there is none. Neither means that Tailcat is starting.
    private(set) var url: String?
    private(set) var error: String?
    /// Keeps the link across restarts. The key is on disk only then, so the file is also the setting.
    private(set) var stable: Bool

    private let helper: URL
    private let keyURL: URL
    private let retryDelay: TimeInterval
    private var port: UInt16?
    private var key = ""
    private var secret = ""
    private var process: Process?
    private var input: FileHandle? // the helper exits when this closes, even if the app is killed
    private var output = Data()
    private var run = 0 // tells late events of an earlier helper apart

    nonisolated static var defaultKeyURL: URL {
        SettingsStore.defaultURL.deletingLastPathComponent().appendingPathComponent("tailcat.key")
    }

    init(
        helper: URL = Bundle.main.bundleURL.appendingPathComponent("Contents/Helpers/tailremote-tailcat"),
        keyURL: URL = Tailcat.defaultKeyURL,
        retryDelay: TimeInterval = 5
    ) {
        self.helper = helper
        self.keyURL = keyURL
        self.retryDelay = retryDelay
        stable = Self.keyExists(at: keyURL)
    }

    /// The helper proves with the secret that a request on the loopback port comes from it.
    func accepts(_ candidate: String) -> Bool {
        DirectNetworkConfig.constantTimeEqual(candidate, secret)
    }

    func start(port: UInt16) {
        self.port = port
        restart()
    }

    func stop() {
        run += 1
        if let process, process.isRunning { kill(process.processIdentifier, SIGKILL) }
        process = nil
        try? input?.close()
        input = nil
        secret = ""
        url = nil
        error = nil
    }

    /// Ends Tailcat until the next start(), as its port does not work.
    func fail(_ message: String) {
        port = nil
        stop()
        error = message
    }

    /// Replaces the link. If this throws, the old one still works. The old helper still runs when it calls `announce`.
    func rotate(announce: () -> Void) throws {
        let next = try Self.newKey()
        if stable { try Self.save(next, to: keyURL) }
        key = next
        announce()
        restart()
    }

    func setStable(_ keep: Bool, announce: () -> Void = {}) throws {
        guard keep != stable else { return }
        if keep {
            if key.isEmpty { key = try Self.newKey() }
            try Self.save(key, to: keyURL)
            stable = true
        } else {
            guard unlink(keyURL.path) == 0 || errno == ENOENT else {
                throw PlatformError("Could not remove tailcat.key: " + String(cString: strerror(errno)), status: 500)
            }
            stable = false
            try rotate(announce: announce)
        }
    }

    /// For `tailremote direct rotate-token` while the app is not running.
    nonisolated static func rotateStoredKey(at url: URL = defaultKeyURL) throws {
        if keyExists(at: url) { try save(newKey(), to: url) }
    }

    // MARK: - Helper

    private func restart() {
        guard port != nil else { return }
        stop()
        do {
            if key.isEmpty { key = try stable ? Self.load(from: keyURL) : Self.newKey() }
            launch()
        } catch {
            report(error.localizedDescription)
        }
    }

    private func launch() {
        run += 1
        let run = run
        output = Data()
        secret = LocalKeyStore.generateKey()
        guard let port, !secret.isEmpty else { return retry("Could not start Tailcat: no random data") }
        guard FileManager.default.isExecutableFile(atPath: helper.path) else { return retry(Self.missing) }

        let child = Process(), stdin = Pipe(), stdout = Pipe()
        child.executableURL = helper
        child.standardInput = stdin
        child.standardOutput = stdout
        stdout.fileHandleForReading.readabilityHandler = { [weak self] handle in
            let data = handle.availableData
            if data.isEmpty {
                handle.readabilityHandler = nil
                try? handle.close()
            }
            DispatchQueue.main.async { MainActor.assumeIsolated { self?.received(data, run: run) } }
        }
        do {
            try child.run()
        } catch {
            stdout.fileHandleForReading.readabilityHandler = nil
            stop() // the handler may already have seen the end of the pipe, which must not replace this reason
            return retry("Could not start Tailcat: " + error.localizedDescription)
        }
        process = child
        input = stdin.fileHandleForWriting
        // A helper which is already gone must not take the app down with SIGPIPE.
        _ = fcntl(stdin.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1)
        try? input?.write(contentsOf: Data("\(port) \(secret) \(key)\n".utf8))
    }

    private func received(_ data: Data, run: Int) {
        guard run == self.run else { return }
        guard !data.isEmpty else {
            stop()
            return retry("Tailcat stopped unexpectedly, retrying")
        }
        output.append(data)
        while let end = output.firstIndex(of: 10) {
            show(String(decoding: output[..<end], as: UTF8.self))
            output.removeSubrange(...end)
        }
    }

    private func show(_ line: String) {
        if line.hasPrefix("!") { return report(String(line.dropFirst())) }
        let parts = line.split(separator: " ")
        guard parts.count == 2 else { return }
        let next = String(parts[1])
        do {
            if stable && next != key { try Self.save(next, to: keyURL) }
            key = next
            url = String(parts[0])
            error = nil
        } catch {
            report(error.localizedDescription)
        }
    }

    private func report(_ message: String) {
        url = nil
        error = message
    }

    private func retry(_ message: String) {
        report(message)
        let run = run
        DispatchQueue.main.asyncAfter(deadline: .now() + retryDelay) { [weak self] in
            MainActor.assumeIsolated {
                guard let self, run == self.run else { return }
                self.launch()
            }
        }
    }

    // MARK: - Key

    private nonisolated static func newKey() throws -> String {
        let key = LocalKeyStore.generateKey()
        guard !key.isEmpty else { throw PlatformError("Could not start Tailcat: no random data", status: 500) }
        return key
    }

    private nonisolated static func keyExists(at url: URL) -> Bool {
        var info = stat()
        return lstat(url.path, &info) == 0 || errno != ENOENT
    }

    private nonisolated static func save(_ key: String, to url: URL) throws {
        do {
            try writeAtomicPrivateFile(Data(key.utf8), to: url)
        } catch {
            let reason = String(cString: strerror(Int32((error as NSError).code)))
            throw PlatformError("Could not write tailcat.key: " + reason, status: 500)
        }
    }

    /// An unusable key is never replaced here: that would silently change the link.
    private nonisolated static func load(from url: URL) throws -> String {
        func failure(_ reason: String) -> PlatformError {
            PlatformError("Could not read tailcat.key: " + reason, status: 500)
        }
        let fd = open(url.path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
        guard fd >= 0 else { throw failure(String(cString: strerror(errno))) }
        let file = FileHandle(fileDescriptor: fd, closeOnDealloc: true)
        var info = stat()
        guard fstat(fd, &info) == 0, info.st_mode & S_IFMT == S_IFREG, info.st_uid == geteuid(),
              info.st_mode & 0o077 == 0 else {
            throw failure("it must be a file only you can read")
        }
        let data: Data?
        do { data = try file.read(upToCount: 100) } catch { throw failure(error.localizedDescription) }
        // 64 hex digits, then ":" and the relay region once known.
        let key = String(decoding: data ?? Data(), as: UTF8.self)
        guard key.range(of: #"^[0-9a-f]{64}(:[0-9]{1,9})?\z"#, options: .regularExpression) != nil else {
            throw failure("it is damaged")
        }
        return key
    }
}
