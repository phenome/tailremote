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

#### The macOS certificate

The macOS app is signed with a certificate of this fork's own. It is not from Apple, so macOS still warns at the first start of a download. But it is the same for every release, and the app's designated requirement names it. macOS can therefore take an update for the same app, and keep Screen Recording and Accessibility. The updater of an app with this certificate refuses an update without it.

To make it, once, on Linux with OpenSSL 3 or on macOS:

1. Run `./macos/make-certificate.sh <new folder>`. It writes `certificate.p12`, the same file as base64, and `password.txt`, and prints the certificate's SHA-1 fingerprint.
2. Set `own_certificate` in `macos/release.sh` to this fingerprint, and commit it. Until then, a release stops with an error.
3. Make the environment `macos-signing`, limited to `main` and `release-*`, and add the two secrets to it:
   ```sh
   gh api -X PUT repos/phenome/tailremote/environments/macos-signing --input - <<< '{"deployment_branch_policy":{"protected_branches":false,"custom_branch_policies":true}}'
   for branch in main 'release-*'; do gh api repos/phenome/tailremote/environments/macos-signing/deployment-branch-policies -f name="$branch"; done
   gh secret set MACOS_CERT_P12 --repo phenome/tailremote --env macos-signing < <folder>/certificate.p12.base64
   gh secret set MACOS_CERT_PASSWORD --repo phenome/tailremote --env macos-signing < <folder>/password.txt
   ```
   Do this before the first release: GitHub makes a missing environment itself, without the limit. Do not add them as secrets of the repository, where workflows on every branch can read them.
4. Keep `certificate.p12` and `password.txt` in a password manager, as GitHub does not give secrets back. Then delete the folder.

`build-macos` makes the app and has no secrets. `sign-macos` signs it on a machine of its own, and deletes the keychain before it installs or starts anything else. If it fails, or gets no machine, choose **Re-run failed jobs**: this signs the same app again, for up to 30 days.

- **This protects the key** from the programs which the build gets from npm, pip and Homebrew, from the app itself, and from workflows on other branches.
- **It does not protect the app.** If one of these programs changes the app during the build, it is signed all the same. Homebrew, pip and zopfli also run after the signing, next to the finished DMG, which is not checked again. Either is one bad release, and not a lost key.
- **It does not protect against somebody who can push to `main` or a `release-*` branch**, or who has the owner's GitHub account. The environment asks for no approval, as the same account would give it.
- The job's secrets may stay in the memory of GitHub's own runner program until the job ends, also after the keychain is gone.

A notarized app needs the key and the Apple login longer: the DMG is made, signed and sent to Apple before the keychain, which also holds this login, is deleted. Only Apple's tools and this repository's scripts run until then.

A new certificate is a new app for macOS: everyone has to install that version from the DMG, as the updater refuses it, and allow both permissions again. Say so in the release notes. This is necessary in three cases:

- **It expires**, after 20 years. Installed apps go on working, but nothing new can be signed.
- **The key is lost.**
- **The key leaks.** Somebody could then sign an app which macOS and the updater take for TailRemote. Nobody can revoke the certificate, so also ask users to remove the old version. To reach them through the updater, the attacker would also have to publish a release here. But an app that a user installs by hand, or that another program puts on the Mac, needs no release. Where **Remote Unlock** is on, its background service, which runs as root, trusts every app ever signed with this certificate: such an app could control the locked screen, and in the place of the installed app it would run as root.

With `macos_signing` set to `adhoc`, the release has no certificate: installed apps that have one refuse it. For an app that Apple has checked, join the Apple Developer Program, add the secrets `MACOS_CERT_P12` (a Developer ID Application certificate, in place of the fork's own), `MACOS_CERT_PASSWORD`, `APPLE_ID`, `APPLE_TEAM_ID` and `APPLE_APP_PASSWORD` to the same environment, and run the workflow with `macos_signing` set to `developer-id`. That is a new certificate too. An app you signed yourself with an Apple certificate only updates itself to one from the same Apple team, and one with your own self-signed certificate only to one with the same certificate.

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
