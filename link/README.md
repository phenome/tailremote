# TailRemote private pairing

This Linux x86-64 command only pairs devices. It never starts the legacy host
or a desktop worker. No desktop, input, direct route or video is advertised.

Build inside a disposable Linux amd64 container with Go 1.27.4 or newer.
From this directory run `./build.sh /out`. This produces `/out/host` and
`/out/viewer/`. Publish only the contents of the viewer directory at
`https://phenome.github.io/tailremote/` with the WASM MIME type
`application/wasm`. Keep the matching Go runtime JS and WASM together. Before
release provide the corresponding source at the release revision, the AGPL
license and dependency notices including Tailcat's BSD license.

Run `./host --display DP-1` as the desktop user from a private terminal.
The display name and optional `--control` flag are local selections reserved
for desktop integration. This build validates the name's syntax only. Control
will allow access to the entire session, even when sharing a single display.
Ctrl+C stops the process.

Open the terminal's private link on another trusted device. Send the separate
code through a different private channel and enter it in the password field.
The link contains a WireGuard PSK. Keep both credentials private. Anyone with
both can redeem the invitation first. There is no user identity check.
Browser extensions, history synchronization, terminal scrollback, clipboard
managers and scripts or service workers on the shared Pages origin can see
secrets. Use a trusted browser and audit that origin before publication.
Tailcat contacts its public map and relay infrastructure after Connect.
The relay can observe endpoint metadata. Use only with trusted peers.

## Integration contract

* `cmd/host/main_linux.go` owns terminal delivery, the ephemeral Tailcat
  server and its virtual port 45900. `admit.go` accepts one authenticated
  stream. The link contains exactly `#v=1&a=tc…&e=UNIX_SECONDS`. The
  independent code is 32 random bytes in unpadded base64url. The first
  message is `{"t":"hello","v":1,"k":"…"}` inside the tunnel. A failed
  attempt returns `{"t":"error","code":"denied"}` or `expired` when still
  reachable. The host closes admission after five minutes or one claim.
  Four pending attempts, five seconds each, burst six with one token every
  two seconds. A closed listener looks unreachable. Create a new invitation
  after teardown.
* `internal/wire` uses a big-endian uint32 byte count including one kind
  byte. Only kind 1 UTF-8 JSON objects are currently accepted (512 bytes for
  hello, 65536 otherwise, absolute record cap 4194304). The host rejects
  binary viewer records. Extend the host-to-viewer reader separately for
  media. Preserve a single writer per transport and bounded queues.
* `cmd/host/session.go` starts **after** admission. It sends
  `{"t":"paired","ends":UNIX_SECONDS}`, pings every five seconds and accepts
  `{"t":"pong"}` or `{"t":"bye"}`. The one-hour cap and 20-second timeout
  end this session. Attach worker startup and signaling here. Only announce
  desktop readiness after worker startup, and video after a frame paints.
* `cmd/wasm/main_js.go` exposes `validTailcat(address)` and
  `openTailcat(address, code, onRecord, onClose)`. The returned handle has
  `send(jsonString)` and `close()`. JSON strings exclude framing. The
  bridge owns hello and calls onRecord with paired and later messages.
  Drop the handle on onClose. `../viewer/pair.js` owns browser lifecycle.
* Direct transport must carry both input and video independently of the
  relay after authenticated bootstrap. Bind its peer to the authenticated
  signaling exchange. Give each path the same local grant and cancellation
  rules. Coordinate ownership, input sequencing and release before switching
  paths. Never open a second admission stream to recover a session.

## Offline browser test

Run `link/tests/docker.sh` from the checkout with the prepared
`phenome-tailremote-web:local` image (Arch, Go, Chromium, Node,
playwright-core, OpenSSL, util-linux, curl). Only the build container needs
network access. The runner mounts the checkout read-only and uses a temporary
output directory. It runs the host and Chromium as an unprivileged user.
Chromium's sandbox is disabled by Playwright within this disposable container.

The fixture serves the actual static build, DERP map and private Tailscale
DERP server on loopback with Docker DNS overrides and an ephemeral certificate.
Only the test client trusts the fixture certificate. The host and WASM have
no test flags. Never publish the fixture, private key or test output.
`tests/run.sh` takes the directory containing host, viewer, fixture and probe.
Use the same offline topology to add desktop tests. This checks neither live
Pages deployment nor public DERP performance.
