# Development, Packaging & Testing

This document covers building TailRemote from source, signing/notarizing macOS releases, and running end-to-end tests.

---

## Build from Source

### macOS
Requires Xcode Command Line Tools (Swift 5.10+) on Apple Silicon (macOS 13.0+), CMake for Mbed TLS, and Go for the Tailcat helper:

```sh
./tailrtc/scripts/build_mbedtls_min.sh
./macos/install.sh
open ~/Applications/TailRemote.app
```

This builds `TailRemote.app`, installs it to `~/Applications/TailRemote.app`, and symlinks the CLI to `/opt/homebrew/bin/tailremote`.

The helper is a signed file in `Contents/Helpers`. Set `TAILCAT_HELPER` to use one that is already built, also to let `swift test` run it.

Without an Apple Development certificate, the build is signed ad hoc, and macOS asks for all permissions again after every build. Xcode creates one for any Apple account.

Settings are persisted in `~/Library/Application Support/TailRemote Tailcat/settings.json`.

### Windows
Requires CMake 3.24+ and Visual Studio 2022 Build Tools. See [windows/README.md](../windows/README.md) for full Windows setup and build instructions:

```powershell
.\windows\build.ps1 -Architecture x64
```

#### Tail Assist
This is a program of its own, with the Tailcat helper inside. Build the helper with Go and Bash on any system, then the program on Windows, which also needs Python:

```sh
GOOS=windows ./tailcat/build.sh <dir>
```
```powershell
.\windows\build-assist.ps1 -Helper <dir>\tailremote-tailcat.exe -Version 2.4.0.1
```

`-Tests` also builds `test_assist_host` and `test_assist_policy`, which `build.ps1 -UnitTests` builds too, without the helper. `test_assist_host` needs a screen and an Internet connection.

The icon is drawn in `tailcat/page/assist/icon.svg`. After a change, `windows/assist/icon.sh` makes the others from it, and `tailcat/assist_windows_amd64.syso` with the name and icon of the helper. It needs `rsvg-convert`, `llvm-windres` and Python's Pillow.

### Omarchy / Arch Linux
Requires CMake, Ninja, GCC, `wayland`, `wayland-protocols`, `libpipewire`, `wl-clipboard`, and `curl`, and Go for the Tailcat helper and page:

```sh
./tailrtc/scripts/build_mbedtls_min.sh
bash tailcat/build.sh "$PWD/linux/build/tailcat"
cmake -S linux -B linux/build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTAILCAT_HELPER="$PWD/linux/build/tailcat/tailremote-tailcat"
cmake --build linux/build
ctest --test-dir linux/build --output-on-failure
```

`tailcat/build.sh` runs the helper's tests and builds the helper, which goes into the `tailremote` executable, and the page in `viewer/`. The host runs the helper as its own process, from an unnamed file in `/var/tmp`. Without `TAILCAT_HELPER`, `tailremote` builds as upstream does, and its Tailcat tab says that this build does not include Tailcat.

### Slim WebRTC Source Build (macOS Benchmark / Receiver Harness Only)
Production macOS, Windows, and Linux builds use the in-tree C `tailrtc/` engine. If you want to run the macOS head-to-head `MediaTransport` benchmark against libwebrtc M158 as a reference receiver:

```sh
# macOS: build slim WebRTC.xcframework for the reference receiver / benchmark harness
./scripts/webrtc/build-macos.sh
TAILREMOTE_WEBRTC_LOCAL_PATH=/path/to/WebRTC.xcframework swift test --package-path macos
```

---

## Packaging & Notarization (macOS Release)

To build a signed `.dmg` and `.zip` for distribution (requires a `Developer ID Application` certificate):

```sh
# One-time setup for Apple notarization credentials
xcrun notarytool store-credentials tailremote \
  --apple-id <your-apple-id> \
  --team-id <YOUR_TEAM_ID> \
  --password <app-specific-password>

# Build, sign with hardened runtime, notarize, and staple
NOTARY_PROFILE=tailremote ./macos/release.sh
```

Output artifacts are written to `macos/dist/`.

---

## Publishing a Release of This Fork

The version is upstream's with one more number, which counts the fork's releases: `2.4.0.1`, `2.4.0.2`, and `2.5.1.1` after merging upstream's v2.5.1. A suffix such as `-tailcat.2` does not work: the macOS updater ignores it.

1. Name the section in `CHANGELOG.md` after the version, with the release's date. It becomes the release notes. Set the same version in `macos/Packaging/Info.plist`, `linux/CMakeLists.txt` and `linux/packaging/arch/PKGBUILD`, for builds from source.
2. If `tailcat/` or `web/icon*` changed, run `./tailcat/build.sh <dir>` and publish everything in `<dir>/viewer/`, with `.nojekyll`, as `https://phenome.github.io/tailremote/`. Its folder `assist/` is the page of Tail Assist's links.
3. Run the **Release** workflow with the version, and leave the other inputs as they are. It builds the packages with the Go version in `tailcat/go.mod`, and creates a draft release with them, `SHA256SUMS.txt` and `latest.json`.
4. Check the draft and publish it as the latest release, not as a pre-release. This creates the tag. Installed hosts look for updates at `releases/latest/download/latest.json`, so they see it from then on.

To build again, delete the draft first.

The macOS app is signed ad hoc. For a signed one, join the Apple Developer Program, add the secrets `MACOS_CERT_P12` (a Developer ID Application certificate), `MACOS_CERT_PASSWORD`, `APPLE_ID`, `APPLE_TEAM_ID` and `APPLE_APP_PASSWORD`, and run the workflow with `macos_signing` set to `developer-id`. An app you signed with your own certificate only updates itself to one from the same Apple team.

The normal Windows app is switched off until it has Tailcat. The comment above `build-windows` in the workflow says what to change then.

Tail Assist has the workflow of the same name, and tags such as `tail-assist-v2.5.1.1`:

1. Publish the page first (step 2 above), as its links open there.
2. Run the workflow with only the version. It builds and tests the program, and publishes nothing. Its page on GitHub has the program as an artifact.
3. Run it again with `release`. This also creates a draft pre-release with the program and `SHA256SUMS.txt`, and attests both. An attestation is a public entry which stays forever.
4. Check the draft's program with Microsoft Defender on Windows: unsigned programs are sometimes taken for malware. Write the notes, and publish it as a pre-release, never as the latest release, where installed hosts look for updates.

The same commit does not give the same program again if GitHub has a newer Visual Studio by then, so test the draft's file, not the first run's.

---

## End-to-End Tests

With a virtual display active on macOS, run the visual input fixture on the host:

```sh
swift tests/e2e/input-fixture.swift
```

On the viewer machine (Chrome + Node.js 22+):

```sh
HEADED=1 node tests/e2e/viewer.mjs "$HOST_URL/display/virtual" --fixture
```
