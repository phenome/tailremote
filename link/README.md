# TailRemote private desktop

## Native display chooser

Run `./tailremote` from the extracted [release](release/README.md).
For a development build, place the Linux CMake
`tailremote` executable built with `-DTR_BUILD_CAPTURE=ON` next to the Go launcher as
`tailremote-host`. The native executable still accepts the usual LAN and
Tailscale commands. Run the launcher in a private terminal as the desktop
user. The link expires in five minutes. Send the code separately.

- `tailremote` permits all displays and allows one temporary
  display. Use `tailremote --display DP-1` to restrict the invitation to one
  output and prohibit temporary displays.
- `--control` grants keyboard and pointer access to the entire login session,
  independently of display permissions. The default is view only.

Open the private link with the matching staged Pages viewer in a secure
browser with WebCodecs H.264 decoding and canvas captureStream support.
Select a display to start capture. The toolbar shows Relay initially and
Direct after a successful WebRTC upgrade. The display menu lets you switch
outputs. A vanished output clears the picture and returns you to the chooser.
Use Stream for Standard (60 fps, 12 Mbps target) or Data Saver (30 fps,
3 Mbps target), desktop fit or actual pixels, and a playback statistics
overlay. Actual frame rate depends on content, hardware and transport.
Touch viewers retain local pinch zoom. Add `--audio` for login-wide
PipeWire output, `--clipboard` for the login clipboard, or `--files` for
uploads to `~/Downloads/TailRemote` and explicit downloads selected with
repeatable `--offer FILE`. Use `--full-access` for all three plus control.
A display pin keeps its video and temporary display restrictions with
every combination. See [startup and limits](../README.md#choose-what-to-share)
before granting access. Host administration remains unavailable.

On Hyprland, **Add virtual display** creates and opens a temporary output.
Use Displays to match the viewer size, change scaling or remove the output.
Switching displays or routes keeps it available. The host verifies ownership
before changing it and tries to remove it when sharing ends. If creation has
an unknown outcome or removal fails, check the host's monitor list. A forced
kill, lost compositor or ambiguous acknowledgement can leave an output behind.
A same-name replacement is never adopted. Hyprland's name-based commands
cannot exclude a concurrent replacement during the command itself.

The bridge supports up to 16 connected Wayland outputs, including outputs
outside a display pin. At capacity, creating a temporary display fails before
changing the desktop. Above capacity, the chooser reports the limit.

The bridge requires Hyprland lock notifications alongside the logind and
compositor checks. A lock or unlock event ends the grant even between polls.
Disconnect, lock, failed session verification, a heartbeat timeout or the
one-hour limit ends the grant. Use a new invitation to reconnect. The
[isolated lab](tests/lab/README.md) verifies both routes using simulated login
and lock replies on headless Sway.

### Native bridge protocol

The two-field paired response stays unchanged. The native host sends
`bridge` version 2 in place of the preview's `ready`. It accepts one typed
RPC at a time with increasing positive 32-bit IDs. `status` lists only permitted
outputs. `select` takes `displayID` and returns the pipe-local session ID
`desktop` and a new epoch. `stream` takes that session ID, epoch and a
`dataSaver` boolean. `stats` and `stop` take the session ID and epoch.
Unpinned sessions allow `create` with logical integer `width`, `height` and
boolean `hiDPI`, `mode` with those fields and `displayID`, and `remove` with
`displayID`. The minimum is 640 × 480 logical and the maximum is 7680 × 4320
physical pixels. Repeated creation returns the same verified display.
Only the trusted launcher can reset the route. The native host retains
the last response for reconciliation during a route change.

V2 video records prepend a big-endian uint32 epoch to the preview header.
The viewer drops stale epochs and waits for a new keyframe. With control or any new
grant it reports `presented` after the video element presents that frame.
Input carries the epoch
and canonical base64 of a bounded upstream input packet. The launcher
decodes up to 200 bytes and sends the native endpoint a byte array.
The native host checks the grant, active output binding, epoch, input
format and lock state before dispatching through TailRemote's input handler.

The optional capabilities in `status` enable audio, clipboard and file
operations on the same authenticated route. Older chooser hosts omit
them. A new presentation after a route or display change invalidates
old media, selections in flight and download tokens. The viewer can
query recent completion results before asking for a manual retry.

With clipboard and control enabled, wait for a keyboard paste and the
following keystrokes to finish before pasting again. A second shortcut
shows “Paste busy” without taking another snapshot. The viewer queues up
to 768 input actions behind a paste and reserves matching releases for
held keys and buttons. “Input queue full” means additional input was
skipped. Check the desktop before retyping it.

## Original single-display preview

A Linux x86-64 host shares one Wayland output through an authenticated
Tailcat relay and attempts a [direct WebRTC connection](DIRECT.md) once
the desktop is ready. The viewer needs a secure context and WebCodecs with H.264
Annex B support. Use the [capture build instructions](../linux/CAPTURE.md)
and place the production `tailremote-capture` beside `host`. Keep the
directory writable only by trusted users. Never distribute the Sway test build.

For a distributable preview, use the [Docker release build and validation](release/README.md).
The raw development build below omits the release source pin and notices.

Build inside a disposable Linux amd64 container with Go 1.27.4 or newer.
From this directory run `./build.sh /out`. This produces `/out/tailremote`, `/out/host` and
`/out/viewer/`. Publish only the contents of the viewer directory at
`https://phenome.github.io/tailremote/` with the WASM MIME type
`application/wasm`. Keep the matching Go runtime JS and WASM together. Before
release provide the corresponding source at the release revision, the AGPL
license and dependency notices including Tailcat's BSD license.

Run `./host --display DP-1` as the desktop user from a private terminal.
Use the exact name of a local output. The default is view only. Add
`--control` to permit keyboard and pointer control of the entire session.
Click the visible desktop to focus it. Browser and OS shortcuts can intercept
keys. Stopping the host with Ctrl+C or pressing Disconnect ends the session.
Check lock integration on the target compositor before sharing sensitive
material. Stop sharing before using a locker without verified revocation.

Open the terminal's private link on another trusted device. Send the separate
code through a different private channel and enter it in the password field.
The link contains a WireGuard PSK. Keep both credentials private. Anyone with
both can redeem the invitation first. There is no user identity check.
Browser extensions, history synchronization, terminal scrollback, clipboard
managers and scripts or service workers on the shared Pages origin can see
secrets. Use a trusted browser and audit that origin before publication.
Tailcat contacts its public map and relay infrastructure after Connect.
The relay can observe endpoint metadata. WebRTC uses Google's STUN service
for address discovery and can reveal local addresses to the paired peer.
Use only with trusted peers. The desktop shows Direct or Relay while connected.
If direct fails, input is released and the viewer tries to resume over Tailcat.

## Preview integration contract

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
* `internal/wire` uses a big-endian uint32 count including a one-byte kind.
  Kind 1 carries UTF-8 JSON objects (hello 512 bytes, controls up to 65536,
  desktop commands up to 512). Only worker and host output may contain kind
  2. Its body begins with u32 sequence, u64 monotonic microseconds and u8
  flags followed by Annex B, as specified in [CAPTURE.md](../linux/CAPTURE.md).
  Count is capped at 4194304. Use `wire.ReadControl` for viewer input and
  `wire.ReadDesktop` for host output. `wire.Record{Kind, Body}.Write(w)`
  includes framing.
* `session` sends `{"t":"paired","ends":UNIX_SECONDS}` after authentication.
  The host passes the admitted connection to `direct.Open` and uses the same
  desktop worker and one-hour deadline across both routes. The link returns
  one JSON body per Read and frames each record sent with Send. Close
  interrupts both directions.
  The host keeps one pending frame and one in flight. On overflow it drops
  stale video, skips dependent deltas and requests an IDR once the send
  completes. It keeps draining worker output for errors during the send.
* Only desktop launches the worker. It sends `{"t":"ready","control":false}`
  (or true for the local grant) after worker startup. The host sends ping
  every five seconds. The viewer sends `{"t":"pong"}`, `{"t":"bye"}` and
  worker commands. Missing pong for 20 seconds ends sharing. Worker errors
  use `{"t":"error","code":"…"}`. Launch failure is `worker_failed`,
  startup timeout is `startup_timeout`, truncated output is `read_failed`.
  If a write is outstanding, close immediately to discard media. The viewer
  may then see connection loss instead of the worker error.
* `openRemote(address, code, onRecord, onClose, onRoute)` wraps the WASM
  pairing bridge. Its close callback distinguishes dial failure (unreachable),
  pair_write_failed, pair_read_failed, pair_invalid, denied and expired.
  Only an explicit denial is shown as an access denial. The route callback
  updates the label independently of painting. After ready, create `openDesktop(control, send, fail)` and call
  `channel.upgrade()` once. Records are JSON strings or Uint8Array video
  bodies starting with the sequence number. The desktop's `video(body)` decodes
  frames. Only a successful canvas paint reveals the desktop and enables input.
  Call `close()` on teardown. Keep one authenticated owner for both directions
  and never reopen admission to recover a path.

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
The pairing suite runs a copy of the host beside a temporary startup-only fixture.
Run `link/tests/lab/run.sh "$PWD" tests/relay.cjs` from the repository root
for the [isolated desktop suite](tests/lab/README.md). It disables WebRTC,
observes DERP traffic alongside changing canvas pixels, checks real GTK input
and cuts the relay. Run `link/tests/lab/run.sh "$PWD" tests/direct.cjs`
to verify direct traffic with DERP suspended and fallback after direct loss.
These tests cover neither live Pages nor public DERP.

## Public DERP pairing smoke test

Run `link/tests/public.sh` from the checkout with the same Docker image.
This opt-in test contacts the public Tailcat map and relay and may contact
STUN during direct negotiation. It exposes network metadata to those services.
Only phenome.github.io resolves to container loopback. Chromium trusts the
temporary static server's certificate by key pin. No ports are published.
The host uses an ephemeral invitation and a startup-only worker with no
desktop access. The test checks incoming DERP WebSocket traffic, pairing,
disconnect, host exit and CSP violations. It does not verify live Pages,
video or direct connectivity. Never enable raw browser or terminal tracing
during pairing.

The invitation selects one region. The WASM client declines netcheck's
HTTPS HEAD requests to `*.ipn.dev/derp/probe` before browser fetch because
latency cannot affect that selection. Keep the viewer's relay policy WSS-only.
