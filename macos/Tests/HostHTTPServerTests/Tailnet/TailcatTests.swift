import CoreImage
import Network
import XCTest
@testable import TailRemote

@MainActor
final class TailcatTests: XCTestCase {
    /// Behaves as tailcat/main.go does, and notes what it got.
    private static let script = """
    read -r port secret key; echo "$port $secret $key $$" >"$0.in"
    key=${key%%:*}; echo "link:$key $key:7"; exec cat
    """
    private var dir: URL!
    private var host: HostController!
    private var server: HostHTTPServer!
    private var port: UInt16 = 0
    private var helper: URL { dir.appendingPathComponent("helper") }
    private var keyURL: URL { dir.appendingPathComponent("tailcat.key") }

    override func setUp() async throws {
        dir = FileManager.default.temporaryDirectory.appendingPathComponent("Tailcat-\(UUID())")
        try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: true)
        setenv("TAILREMOTE_SETTINGS_PATH", dir.appendingPathComponent("settings.json").path, 1)
        try write(Self.script)
        try Data("<!doctype html><script></script>".utf8).write(to: dir.appendingPathComponent("index.html"))
        let host = HostController()
        host.directConfig = DirectNetworkConfig(enabled: false, token: "A3K9M7")
        host.tailcat = Tailcat(helper: helper, keyURL: keyURL, retryDelay: 0.3)
        self.host = host
        server = HostHTTPServer(
            webRoot: dir, port: 0, handler: { await host.handle($0) },
            createUpload: { _, _, _, _, _, _ in throw PlatformError("unused", status: 500) }, downloadLookup: { _ in nil },
            localKeyURL: LocalKeyStore.defaultURL, directFailed: { await host.directFailed($0) }
        )
        port = try await server.startTailcat(
            accepts: { await host.tailcat.accepts($0) }, failed: { await host.tailcat.fail("port: " + $0.localizedDescription) }
        )
    }

    override func tearDown() async throws {
        host.tailcat.stop()
        await server.stop()
        unsetenv("TAILREMOTE_SETTINGS_PATH")
        try FileManager.default.removeItem(at: dir)
    }

    private func write(_ script: String) throws {
        try Data("#!/bin/sh\n\(script)\n".utf8).write(to: helper)
        chmod(helper.path, 0o700)
    }

    /// PORT SECRET KEY PID
    private func input() throws -> [String] {
        try String(contentsOf: URL(fileURLWithPath: helper.path + ".in"), encoding: .utf8).split(whereSeparator: \.isWhitespace).map(String.init)
    }

    private func wait(_ what: String, seconds: Double = 5, line: UInt = #line, _ done: () -> Bool) async throws {
        let end = Date().addingTimeInterval(seconds)
        while !done() {
            guard Date() < end else { return XCTFail("\(what): url \(host.tailcat.url ?? "-"), error \(host.tailcat.error ?? "-")", line: line) }
            try await Task.sleep(nanoseconds: 5_000_000)
        }
    }

    @discardableResult
    private func link(not old: String? = nil, line: UInt = #line) async throws -> String {
        try await wait("link", line: line) { host.tailcat.url != nil && host.tailcat.url != old }
        return host.tailcat.url ?? ""
    }

    private func start() async throws -> String {
        host.tailcat.start(port: port)
        return try await link()
    }

    private func reopen() {
        host.tailcat.stop()
        host.tailcat = Tailcat(helper: helper, keyURL: keyURL, retryDelay: 0.3)
        host.tailcat.start(port: port)
    }

    private func rotate() async -> Result<DirectNetworkConfig, Error> {
        await withCheckedContinuation { done in host.updateDirect(rotateToken: true) { done.resume(returning: $0) } }
    }

    private func request(_ path: String, _ method: String = "GET", secret: String?, origin: Bool = true, port: UInt16? = nil, cookie: String = "") async throws -> WireResponse {
        let port = port ?? self.port
        var lines = ["\(method) \(path) HTTP/1.1", "Host: 127.0.0.1:\(port)", "Connection: close", "Cookie: tr_direct=\(cookie)"]
        if let secret { lines.append("X-TailRemote-Tailcat: \(secret)") }
        if origin { lines.append("Origin: http://127.0.0.1:\(port)") }
        if method == "POST" { lines.append("Content-Length: 2") }
        let text = lines.joined(separator: "\r\n") + "\r\n\r\n" + (method == "POST" ? "{}" : "")
        return try await Task.detached {
            let client = try TCPClient(port: port)
            try client.write(text)
            return try client.response()
        }.value
    }

    private func local(_ path: String, _ method: String = "GET", _ body: String = "") async -> (status: Int, json: [String: Any]) {
        let answer = await host.handle(HostRequest(
            method: method, path: path, body: Data(body.utf8), local: true, direct: false, directToken: nil, clientIP: nil, hostHeader: nil
        ))
        return (answer.status, (try? JSONObject.decode(answer.body)) ?? [:])
    }

    private func offer(tailcat secret: String? = nil, token: String? = nil) async -> Int {
        await host.handle(HostRequest(
            method: "POST", path: "/api/offer", body: Data("{}".utf8), local: false, direct: true,
            directToken: token, tailcatSecret: secret, clientIP: "127.0.0.1", hostHeader: nil
        )).status
    }

    // MARK: - Listener

    func testListenerOnlyAcceptsTheCurrentHelper() async throws {
        let before = try await request("/", secret: "")
        XCTAssertEqual(before.status, 403, "no helper has started")
        _ = try await start()
        let secret = try input()[1]
        XCTAssertEqual(secret.count, 64)
        let lan = try await freePort()
        for enabled in [false, true] {
            let config = DirectNetworkConfig(enabled: enabled, port: lan, token: "A3K9M7")
            try await server.configureDirect(config)
            host.directConfig = config
            for wrong in [nil, "", "A3K9M7", String(secret.dropLast()), secret + "0", String(repeating: "0", count: 64), nil, ""] as [String?] {
                for path in ["/", "/api/status", "/t/A3K9M7", "/?token=A3K9M7"] {
                    let answer = try await request(path, secret: wrong, cookie: "A3K9M7")
                    XCTAssertEqual(answer.status, 403, "\(path) with \(wrong ?? "no header")")
                }
            }
            let page = try await request("/", secret: secret)
            XCTAssertEqual(page.status, 200, "wrong guesses lock nobody out")
            let status = try await request("/api/status", secret: secret)
            XCTAssertEqual(status.status, 200)
            XCTAssertNil(status.json["tailcat"])
            XCTAssertNil(status.json["deviceId"])
            XCTAssertNil(status.json["url"] as? String)
            XCTAssertNil(status.json["direct"])
            XCTAssertEqual((status.json["lan"] as? [Any])?.count, 0)
            let device = try await request("/api/device", secret: secret)
            XCTAssertNotNil(device.json["name"])
            XCTAssertNil(device.json["deviceId"])
            for (path, method) in [("/api/peers", "GET"), ("/api/wake", "POST"), ("/api/direct", "POST"), ("/api/tailcat", "POST"), ("/api/update/check", "POST")] {
                let answer = try await request(path, method, secret: secret)
                XCTAssertEqual(answer.status, 403, path)
            }
            let foreign = try await request("/api/offer", "POST", secret: secret, origin: false)
            XCTAssertEqual(foreign.status, 403)
        }
        let viewer = try await request("/api/status", secret: nil, port: lan, cookie: "A3K9M7")
        XCTAssertEqual(viewer.status, 200, "wrong guesses lock no LAN viewer out")
        XCTAssertNil(viewer.json["tailcat"])
        XCTAssertNotNil(viewer.json["deviceId"])
        XCTAssertNotNil(viewer.json["direct"])
        let status = await local("/api/status")
        XCTAssertEqual((status.json["tailcat"] as? [String: Any])?["url"] as? String, host.tailcat.url)
    }

    private func freePort() async throws -> UInt16 {
        let probe = TailHTTPServer(host: "127.0.0.1", port: 0)
        let task = Task { try await probe.run { _ in .error("", status: 500) } }
        try await probe.waitUntilListening()
        let port = await probe.listeningPort
        await probe.stop()
        _ = try? await task.value
        return try XCTUnwrap(port)
    }

    func testBusyPortIsReportedAsSuch() async throws {
        let second = TailHTTPServer(host: "127.0.0.1", port: port)
        do {
            try await second.run { _ in .error("", status: 500) }
            XCTFail("the port is in use")
        } catch {
            XCTAssertEqual(error as? NWError, .posix(.EADDRINUSE))
        }
    }

    func testListenerThatFailsLaterLeavesNoDeadLink() async throws {
        let config = DirectNetworkConfig(enabled: true, port: try await freePort(), token: "A3K9M7")
        try await server.configureDirect(config)
        _ = try await start()
        let pid = pid_t(try input()[3])!
        await server.tailcatListener?.changed(.failed(.posix(.ENETDOWN)), onListening: {})
        try await wait("reason") { host.tailcat.error?.hasPrefix("port: ") == true }
        XCTAssertNil(host.tailcat.url)
        try await wait("helper gone") { kill(pid, 0) != 0 }
        _ = await rotate()
        XCTAssertNotNil(host.tailcat.error, "not \"starting\"")
        XCTAssertNil(host.directError)
        await server.directListener?.changed(.failed(.posix(.ENETDOWN)), onListening: {})
        try await wait("LAN reason") { host.directError != nil }
    }

    // MARK: - Command line

    /// Runs `tailremote start` against this test's host.
    private func startCommand(_ args: [String] = [], running: [pid_t] = [], seconds: Double = 0.6, open: @escaping @Sendable () -> Void = {}) async -> Int32 {
        await withCheckedContinuation { done in
            Thread.detachNewThread { done.resume(returning: TailRemoteCLI.runStart(args: args, running: running, seconds: seconds, open: open)) }
        }
    }

    func testStartSucceedsOnlyWithAWorkingLink() async throws {
        let server = server!, run = Task { try await server.run() }
        try await server.waitUntilListening()
        let listening = await server.listeningPort
        TailRemoteCLI.origin = "http://127.0.0.1:\(listening!)"
        defer { TailRemoteCLI.origin = "http://127.0.0.1:17581" }
        try write("exec cat")
        host.tailcat.start(port: port)
        var code = await startCommand()
        XCTAssertEqual(code, 1, "no link before the deadline")
        try write("echo '!Tailcat relay unreachable'; exec cat")
        reopen()
        code = await startCommand()
        XCTAssertEqual(code, 1, "no link and no other way in")
        host.networkError = "no Tailscale"
        try write(Self.script)
        reopen()
        code = await startCommand(["--stable-link"], seconds: 5)
        XCTAssertEqual(code, 0)
        XCTAssertTrue(host.tailcat.stable)
        code = await startCommand(["--stabel-link"])
        XCTAssertEqual(code, 1)
        XCTAssertTrue(host.tailcat.stable)

        // Another program on our port is neither started over nor "not running".
        LocalKeyStore.remove(at: LocalKeyStore.defaultURL, matching: server.localKey)
        code = await startCommand { XCTFail("opened") }
        XCTAssertEqual(code, 1)
        await server.stop()
        _ = try? await run.value
    }

    func testStartWaitsForAnAppWhichIsQuitting() async throws {
        TailRemoteCLI.origin = "http://127.0.0.1:\(try await freePort())"
        defer { TailRemoteCLI.origin = "http://127.0.0.1:17581" }
        let old = Process(), opened = expectation(description: "opened")
        old.executableURL = URL(fileURLWithPath: "/bin/sleep")
        old.arguments = ["0.7"]
        try old.run()
        let pid = old.processIdentifier
        XCTAssertFalse(TailRemoteCLI.waitForExit([pid], seconds: 0.1))
        let code = await startCommand(running: [pid], seconds: 1.5) {
            XCTAssertFalse(TailRemoteCLI.isAlive(pid), "opened while the old one was quitting")
            opened.fulfill()
        }
        XCTAssertEqual(code, 1, "the stand-in never answers")
        await fulfillment(of: [opened], timeout: 1)
        XCTAssertTrue(TailRemoteCLI.waitForExit([pid], seconds: 1))
    }

    // MARK: - Link

    func testRotateReplacesBothLinksAndRejectsLateOffers() async throws {
        let first = try await start()
        let old = try input()
        var status = await offer(tailcat: old[1])
        XCTAssertEqual(status, 400, "accepted with LAN off, then the empty offer is invalid")
        status = await offer(token: "A3K9M7")
        XCTAssertEqual(status, 401, "LAN is off")
        let result = await rotate()
        XCTAssertNotEqual(try result.get().token, "A3K9M7")
        let second = try await link(not: first)
        XCTAssertNotEqual(first, second)
        try await wait("old helper gone") { kill(pid_t(old[3])!, 0) != 0 }
        status = await offer(tailcat: old[1])
        XCTAssertEqual(status, 401)
        let late = try await request("/", secret: old[1])
        XCTAssertEqual(late.status, 403)
        XCTAssertFalse(FileManager.default.fileExists(atPath: keyURL.path))
        XCTAssertFalse(try String(contentsOf: dir.appendingPathComponent("settings.json"), encoding: .utf8).contains(input()[2].prefix(64)))
    }

    func testFailedRotationKeepsBothLinks() async throws {
        let first = try await start()
        let settings = dir.appendingPathComponent("settings.json")
        try FileManager.default.createDirectory(at: settings, withIntermediateDirectories: true)
        var result = await rotate()
        XCTAssertThrowsError(try result.get())
        try FileManager.default.removeItem(at: settings)

        try host.tailcat.setStable(true)
        try FileManager.default.removeItem(at: keyURL)
        try FileManager.default.createDirectory(at: keyURL, withIntermediateDirectories: true)
        result = await rotate()
        XCTAssertThrowsError(try result.get()) { XCTAssertEqual($0.localizedDescription, "Could not write tailcat.key: Is a directory") }
        XCTAssertEqual(SettingsStore.loadDirectNetwork().token, "A3K9M7")
        XCTAssertEqual(host.directConfig.token, "A3K9M7")
        XCTAssertEqual(host.tailcat.url, first)
        let status = await offer(tailcat: try input()[1])
        XCTAssertEqual(status, 400)
    }

    func testOnlyASuccessfulRotationIsAnnouncedAndBeforeTheHelperEnds() async throws {
        var link = try await start(), told = 0
        host.announceLinkReplaced = { [self] in
            told += 1
            XCTAssertEqual(kill(pid_t((try? input()[3]) ?? "") ?? -1, 0), 0, "the helper carries the message")
        }
        _ = await rotate()
        XCTAssertEqual(told, 1)
        link = try await self.link(not: link)

        _ = await local("/api/tailcat", "POST", #"{"stable":true}"#)
        try FileManager.default.removeItem(at: keyURL)
        try FileManager.default.createDirectory(at: keyURL, withIntermediateDirectories: true)
        let failed = await rotate()
        XCTAssertThrowsError(try failed.get())
        XCTAssertEqual(host.tailcat.url, link)
        XCTAssertEqual(told, 1)

        try FileManager.default.removeItem(at: keyURL)
        for _ in 0..<2 { _ = await local("/api/tailcat", "POST", #"{"stable":false}"#) }
        XCTAssertEqual(told, 2, "only the first one replaced the link")
    }

    func testLinkIsNewOnEachStartUnlessStable() async throws {
        let first = try await start()
        reopen()
        let second = try await link()
        XCTAssertNotEqual(first, second)
        XCTAssertFalse(FileManager.default.fileExists(atPath: keyURL.path))

        var status = await local("/api/tailcat", "POST", #"{"stable":true}"#).status
        XCTAssertEqual(status, 200)
        XCTAssertEqual(host.tailcat.url, second)
        XCTAssertEqual(try FileManager.default.attributesOfItem(atPath: keyURL.path)[.posixPermissions] as? Int, 0o600)
        reopen()
        var kept = try await link()
        XCTAssertEqual(kept, second)
        XCTAssertTrue(try input()[2].hasSuffix(":7"), "the relay region is stored too")

        _ = await rotate()
        let third = try await link(not: second)
        reopen()
        kept = try await link()
        XCTAssertEqual(kept, third)

        host.tailcat.stop()
        try Tailcat.rotateStoredKey(at: keyURL)
        reopen()
        let fourth = try await link()
        XCTAssertNotEqual(fourth, third)

        status = await local("/api/tailcat", "POST", #"{"stable":false}"#).status
        XCTAssertEqual(status, 200)
        let fifth = try await link(not: fourth)
        XCTAssertNotEqual(fifth, fourth, "a stable link that leaked must end")
        XCTAssertFalse(FileManager.default.fileExists(atPath: keyURL.path))
        try Tailcat.rotateStoredKey(at: keyURL)
        XCTAssertFalse(FileManager.default.fileExists(atPath: keyURL.path))
    }

    func testUnusableKeyIsReportedAndNeverReplaced() async throws {
        let good = String(repeating: "a", count: 64)
        func check(_ reason: String, line: UInt = #line, _ prepare: () throws -> Void) async throws {
            try? FileManager.default.removeItem(at: keyURL)
            try prepare()
            reopen()
            XCTAssertEqual(host.tailcat.error, "Could not read tailcat.key: \(reason)", line: line)
            try? FileManager.default.removeItem(atPath: helper.path + ".in")
            try await Task.sleep(nanoseconds: 50_000_000)
            XCTAssertNil(host.tailcat.url, line: line)
        }
        for damaged in ["", "xyz", String(good.dropLast()), good + ":", good + ":x", good + "\n", good + " 1", good + ":1\nx"] {
            try await check("it is damaged") {
                try Data(damaged.utf8).write(to: keyURL)
                chmod(keyURL.path, 0o600)
            }
            XCTAssertEqual(try String(contentsOf: keyURL, encoding: .utf8), damaged)
        }
        try await check("it must be a file only you can read") { try Data(good.utf8).write(to: keyURL); chmod(keyURL.path, 0o644) }
        try await check("it must be a file only you can read") { try FileManager.default.createDirectory(at: keyURL, withIntermediateDirectories: true) }
        try await check("it must be a file only you can read") { XCTAssertEqual(mkfifo(keyURL.path, 0o600), 0) }
        try await check("Permission denied") { try Data(good.utf8).write(to: keyURL); chmod(keyURL.path, 0) }
        try await check("Too many levels of symbolic links") { try FileManager.default.createSymbolicLink(at: keyURL, withDestinationURL: helper) }
        // Replacing the link, or a plain start, ends the problem.
        _ = await rotate()
        try await link()
        XCTAssertTrue(host.tailcat.stable)
    }

    func testKeyThatCannotBeStoredIsReported() async throws {
        try Data(String(repeating: "a", count: 64).utf8).write(to: keyURL)
        chmod(keyURL.path, 0o600)
        try write("read -r port secret key; until [ -e \"$0.go\" ]; do sleep 0.02; done; echo \"link:x $key:7\"; exec cat")
        reopen()
        try FileManager.default.removeItem(at: keyURL)
        try FileManager.default.createDirectory(at: keyURL, withIntermediateDirectories: true)
        try Data().write(to: URL(fileURLWithPath: helper.path + ".go"))
        try await wait("error") { host.tailcat.error == "Could not write tailcat.key: Is a directory" }
    }

    // MARK: - Helper

    func testKilledHelperComesBackWithTheSameLink() async throws {
        let first = try await start()
        for _ in 0..<3 {
            let old = try input()
            kill(pid_t(old[3])!, SIGKILL)
            try await wait("message") { host.tailcat.error == "Tailcat stopped unexpectedly, retrying" }
            XCTAssertFalse(host.tailcat.accepts(old[1]))
            XCTAssertFalse(host.tailcat.accepts(""))
            let again = try await link()
            XCTAssertEqual(again, first)
        }
    }

    func testHelperFailures() async throws {
        let missing = "This build's Tailcat helper is missing or cannot run"
        chmod(helper.path, 0o600)
        host.tailcat.start(port: port)
        XCTAssertEqual(host.tailcat.error, missing)
        try FileManager.default.removeItem(at: helper)
        reopen()
        XCTAssertEqual(host.tailcat.error, missing)

        try Data([0xcf, 0xfa, 0xed, 0xfe] + [UInt8](repeating: 0, count: 64)).write(to: helper)
        chmod(helper.path, 0o700)
        reopen()
        XCTAssertTrue(host.tailcat.error?.hasPrefix("Could not start Tailcat: ") == true, host.tailcat.error ?? "-")
        XCTAssertGreaterThan(host.tailcat.error?.count ?? 0, "Could not start Tailcat: ".count)

        try write("echo '!Tailcat relay unreachable: it answered 503'; exec cat")
        try await wait("the helper's own message") { host.tailcat.error == "Tailcat relay unreachable: it answered 503" }
    }

    /// Without F_SETNOSIGPIPE, writing to a helper that is already gone ends the whole process.
    func testHelperThatKeepsFailingNeitherEndsTheAppNorUsesItUp() async throws {
        let descriptors = { (0..<4096).filter { fcntl($0, F_GETFD) != -1 }.count }
        host.tailcat = Tailcat(helper: helper, keyURL: keyURL, retryDelay: 0)
        for (script, message) in [("#!/bin/sh\nexit 0\n", "Tailcat stopped unexpectedly"), ("#!/none\n", "Could not start Tailcat: ")] {
            try Data(script.utf8).write(to: helper)
            host.tailcat.start(port: port)
            try await Task.sleep(nanoseconds: 200_000_000)
            let before = descriptors()
            // Look at every reason, not only the last one: a late event of a try must not replace it.
            var reasons = Set<String>()
            let end = Date() + 1
            while Date() < end {
                reasons.insert(host.tailcat.error ?? "-")
                await Task.yield()
            }
            XCTAssertLessThan(descriptors(), before + 10, message)
            XCTAssertTrue(reasons.allSatisfy { $0.hasPrefix(message) }, "\(reasons)")
        }
    }

    /// Needs TAILCAT_HELPER, the program from tailcat/build.sh, and the Internet.
    func testRealHelper() async throws {
        guard let path = ProcessInfo.processInfo.environment["TAILCAT_HELPER"] else { throw XCTSkip("no TAILCAT_HELPER") }
        host.tailcat = Tailcat(helper: URL(fileURLWithPath: path), keyURL: keyURL, retryDelay: 0.3)
        try host.tailcat.setStable(true)
        host.tailcat.start(port: port)
        try await wait("link", seconds: 30) { host.tailcat.url != nil }
        let first = host.tailcat.url
        XCTAssertTrue(first?.hasPrefix("https://phenome.github.io/tailremote/#") == true)
        XCTAssertTrue(try String(contentsOf: keyURL, encoding: .utf8).contains(":"))
        host.tailcat.start(port: port)
        XCTAssertNil(host.tailcat.url)
        try await wait("link", seconds: 30) { host.tailcat.url != nil }
        XCTAssertEqual(host.tailcat.url, first)

        let image = try XCTUnwrap(QRCodeImage.make(from: XCTUnwrap(first))?.cgImage(forProposedRect: nil, context: nil, hints: nil))
        let detector = CIDetector(ofType: CIDetectorTypeQRCode, context: nil)
        let padded = CIImage(cgImage: image).composited(over: CIImage(color: .white).cropped(to: CGRect(x: -20, y: -20, width: 392, height: 392)))
        XCTAssertEqual((detector?.features(in: padded).first as? CIQRCodeFeature)?.messageString, first)
    }
}
