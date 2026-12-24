# Private-link desktop worker

Build on x86-64 Linux in the Arch build container. In addition to the Linux
build dependencies, the worker needs Jansson and libsystemd. Install x264
or OpenH264 for software H.264 and libxkbcommon for keyboard input.

```sh
cmake -S linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DTR_BUILD_CAPTURE=ON
cmake --build build --target tailremote-capture
ctest --test-dir build -R test_capture_worker --output-on-failure
```

The target is opt-in so stock host packaging keeps its existing dependencies.
Ship the executable beside the private-link host. The host must authenticate
and claim a single viewer **before** executing the absolute adjacent path
with two pipes and a separate stderr. Never pass secrets or viewer-selected
arguments. The worker has no authentication or network listener.

```text
tailremote-capture --display ID [--control]
```

Use the local user's Wayland environment, with explicit WAYLAND_DISPLAY,
XDG_RUNTIME_DIR and the original login session. Root and WAYLAND_SOCKET
overrides are refused. ID is an exact nonempty wl_output name of at most
63 bytes, such as DP-1. The worker requires wlroots screencopy and pins that
output until it disappears. It never creates a display or opens a portal
picker. Control requires a virtual keyboard and a virtual pointer bound to
that output. Keyboard input can affect the whole session.

The worker checks logind Active and LockedHint at startup and about every
100 ms for login sessions. Hyprland requires a resolvable login session.
Standalone non-Hyprland compositors without a login session, including
headless Sway in the lab, have no logind lock signal. The host must revoke
access on local lock, including lockers that do not update LockedHint.
Close stdin on disconnect, local stop or heartbeat loss, then reap the
worker with a bounded timeout. SIGTERM, SIGHUP and SIGINT also request
cleanup. Input destruction releases held keys, modifiers and buttons.

## Pipes

Integers are unsigned big-endian. Read exactly four bytes for the length,
then exactly that many bytes (1 through 4194304), including a one-byte kind.
Kind 1 carries one UTF-8 JSON object of up to 65536 bytes. Kind 2 is output
only and contains u32 sequence starting at 1, u64 monotonic microseconds,
u8 flags (bit 0 means IDR), then one Annex-B H.264 access unit. Every IDR
includes SPS and PPS. Reset the decoder on a configuration change.

Wait for `{"t":"started"}` before sending commands. This means the first
encoded IDR is available and requested input devices are ready. The worker
starts at 8 fps and 500000 bps. It uses the upstream hardware and software
encoder selection and switches to shared memory on DMA-BUF failure.
A full output pipe holds at most one encoded frame in the worker. Capture
skips frames before encoding while that slot is occupied. Drain stdout
continuously, including during path changes. A keyframe request may follow
frames already in flight.

Send only the following exact objects, with no duplicate or extra keys,
at most 500 commands per one-second window. The host must validate each
event and enforce its own limits. Only the first two work in view-only mode.

| Command | Values |
| --- | --- |
| `{"t":"idr"}` | Request a fresh IDR even on a static output |
| `{"t":"quality","fps":8,"bps":500000}` | Integer fps 1–60 and bps 100000–50000000, requests IDR |
| `{"t":"move","x":0.25,"y":0.5}` | Finite normalized coordinates 0–1 |
| `{"t":"button","button":0,"down":true}` | Integer DOM button 0–4, boolean down |
| `{"t":"wheel","dx":0,"dy":80}` | Finite CSS pixels from −1000 through 1000 |
| `{"t":"key","code":"KeyA","down":true,"mods":1}` | Boolean down, integer mods 0–15 (Shift 1, Ctrl 2, Alt 4, Meta 8) |
| `{"t":"release"}` | Release all on blur, hiding or pointer cancellation |

Key codes are case-sensitive. The exhaustive allowlist is KeyA–KeyZ,
Digit0–Digit9, Numpad0–Numpad9, F1–F24 and the literal DOM names in
[dom_code_to_evdev](src/tr_input_keyboard.c). No raw key numbers or text.

## Terminal outcomes

Clean stdin EOF between records or a handled stop signal exits 0. Fatal
errors exit 1 and send `{"t":"error","code":"display_failed"}` with the
applicable code below when the pipe is writable. The host must treat a
truncated output or unexpected EOF as failure even without an error record.

| Code | Meaning |
| --- | --- |
| display_failed | Invalid arguments, missing Wayland display or lost selected output |
| capture_failed | Missing capture protocol, capture stopped or first frame timed out (8 seconds) |
| encoder_failed | H.264 unavailable, invalid or oversized packet, or persistent encode failure |
| input_failed | Requested input unavailable or input connection failed |
| session_locked | Login session locked or inactive |
| session_failed | Root launch or login state could not be determined |
| control_denied | Input attempted in view-only mode |
| protocol_failed | Invalid, truncated, premature, unsupported or excessive commands |
| read_failed | Stdin or poll failure |
| write_failed | Broken stdout or frame write stalled for 5 seconds |

## Isolated verification

The default CTest uses a nonexistent Wayland socket. For real capture,
decode and input tests use the isolated Docker lab's release hook. It
requires the lab's 640×480 headless Sway output, moving GTK fixture,
fixture-events.log, Python and OpenH264's h264dec. It adds and removes a
second headless output. Never run this against a user desktop.

```sh
/tmp/phenome-tailremote-tests/run.sh "$PWD" phenome-tailremote-lab:6e6d /src/linux/tests/capture_lab.sh
```
