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

Production requires an absolute XDG_RUNTIME_DIR and the explicit
HYPRLAND_INSTANCE_SIGNATURE inherited from the local desktop. The worker
checks that the capture, input and per-instance Hyprland control sockets
have the same peer PID and local UID. It pins the control socket inode.
Both processes must belong to the same local Wayland user login. A process
in a systemd user scope can lack a session cgroup. In that case its owner
must match and logind must list just one local Wayland candidate. If both
processes lack session IDs, XDG_SESSION_ID must identify that candidate.
Any conflicting inherited ID fails the check.

Each check requires logind Active=true and LockedHint=false and a fresh
`j/locked` response of `{"locked":false}` on `.socket.sock`. The worker
uses a 200 ms deadline including suspend time, 80 ms per bus call and
a 256-byte reply limit. It checks before capture, before announcing
readiness, after polling (50 ms timeout even under backpressure), and
again before writing media if input was processed. When Hyprland offers
lock notifications, either transition permanently revokes this grant.
Polling and Wayland dispatch are independent. A brief transition may be
missed and previously sent input and frames cannot be recalled.

On lock, uncertainty, error or unexpected EOF, stop both directions,
discard partial records and queued media and require a fresh local grant.
The worker closes stdout mid-frame on revocation. Close stdin on disconnect,
local stop or heartbeat loss. Bound worker termination independently of
Wayland calls, which can block. SIGTERM, SIGHUP and SIGINT request cleanup.
Input destruction releases held keys, modifiers and buttons.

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

Clean stdin EOF between records or a handled stop signal exits 0.
Hangup with unread or incomplete commands discards them and exits 1. Fatal
errors exit 1 and send `{"t":"error","code":"display_failed"}` with the
applicable code below only between records when the pipe is writable. The host must treat a
truncated output or unexpected EOF as failure even without an error record.

| Code | Meaning |
| --- | --- |
| display_failed | Invalid arguments, missing Wayland display or lost selected output |
| capture_failed | Missing capture protocol, capture stopped or first frame timed out (8 seconds) |
| encoder_failed | H.264 unavailable, invalid or oversized packet, or persistent encode failure |
| input_failed | Requested input unavailable or input connection failed |
| session_locked | Compositor locked, lock transition observed, or login locked or inactive |
| session_failed | Root launch, uncertain login or peer, missing or replaced socket, IPC failure, timeout or invalid reply |
| control_denied | Input attempted in view-only mode |
| protocol_failed | Invalid, truncated, premature, unsupported or excessive commands |
| read_failed | Stdin or poll failure |
| write_failed | Broken stdout or frame write stalled for 5 seconds |

## Isolated verification

The default CTest checks a missing display. For desktop tests use the
following command from the repository root with the Arch lab image.
If needed, build the image with
`docker build -t phenome-tailremote-lab:combined link/tests/lab` and set
`LAB_IMAGE=phenome-tailremote-lab:combined`. Never mount a desktop socket,
home directory or device into the lab.

```sh
docker run --rm --pull=never --network none --user 1000:1000 --cap-drop ALL \
  --security-opt no-new-privileges --tmpfs /work:exec,uid=1000,gid=1000,size=2g \
  -v "$PWD/linux:/src/linux:ro" -v "$PWD/tailrtc:/src/tailrtc:ro" \
  -v "$PWD/shared:/src/shared:ro" -v "$PWD/link/tests/lab:/lab:ro" \
  -w /work "${LAB_IMAGE:-phenome-tailremote-lab:6e6d}" \
  timeout 150 bash /src/linux/tests/capture_lab.sh
```

The script sets `-DTR_BUILD_CAPTURE=ON -DTR_CAPTURE_TEST_SWAY=ON`.
The second option defaults to OFF and adds a separate
`tailremote-capture-sway` target for the standalone headless Sway tests.
Never package this target or the test login library. The production
`tailremote-capture` target always includes the guard.

The lab checks the unmodified production executable without logind, then
simulates login responses and short writes with a test-only preload.
The launcher calls listen on the fake IPC socket before executing Sway, so real kernel
peer credentials match the Wayland server. The Python fixture supplies
the replies. These checks exercise the worker pipes and GTK input events.
Live Hyprland notification timing, Omarchy login configuration, VT changes,
suspend and locker crashes still require a disposable graphical VM.
