# Isolated desktop lab

From the repository root, run each suite against the working tree, including
uncommitted changes. Each invocation creates a fresh isolated desktop.

```sh
link/tests/lab/run.sh
link/tests/lab/run.sh "$PWD" tests/relay.cjs
link/tests/lab/run.sh "$PWD" tests/direct.cjs
```

Run `LAB_GUARD=1 link/tests/lab/run.sh "$PWD" tests/chooser.cjs` for the
native display chooser. This uses the simulated login and lock fixture.
The Sway fixture initially omits the lock notifier to verify refusal, then
advertises a test implementation and delivers transient lock events on the
guard and capture connections. The production binaries have no bypass.
The suite checks the staged viewer and launcher, status restrictions, a disappearing
Wayland socket, lock and verification loss before capture. It then selects
real Sway outputs in the original viewer. The checks require a moving GTK
marker decoded in the video element and input effects in the GTK event log.

* The forced relay cases disable RTCPeerConnection before page load and
  count media bytes and input messages at the Tailcat boundary.
* The direct case requires increasing bytes on a nominated ICE pair while
  relayed video stays flat. Closing the peer with F8 and a button held forces
  fallback. Both devices must release and stale input must have no effect.
* Another trial discards a successful switch reply and closes the peer to
  check reconciliation. The lock test suspends the launcher so the native
  host must stop even when its video pipe cannot drain.

Use `LAB_IMAGE=tailremote-display:lab LAB_GUARD=1 link/tests/lab/run.sh "$PWD" tests/chooser.cjs`
with the prepared combined image. The protected fixtures use no public
NAT, physical monitors or GPU.

The first argument defaults to the harness checkout. With no second argument
the lab runs the capture worker and pairing suites. On source checkouts with
the regression tests it also runs the Go handshake and stalled relay tests,
split terminal input tests and Chromium button and fallback tests.
A supplied script replaces both suites. It runs as
`node tests/relay.cjs "$bin"` from `/src/link` with Playwright Core,
`/usr/bin/chromium`, `PIN`, `SSL_CERT_FILE` and the live private TLS fixture
as in tests/viewer.cjs. Start your own host. The writable directory in
`process.argv[2]` contains host, tailremote-capture, probe, fixture and viewer/.
Set LAB_RELEASE to a local directory containing host and tailremote-capture
to substitute those executables. Include viewer/ to substitute static files too.
For tests/chooser.cjs, also include tailremote and tailremote-host. The
release validation script always stages the packaged viewer for every suite.

HEADLESS-1 is 640×480 with a moving fullscreen GTK window. Read
`process.env.LAB_EVIDENCE + '/fixture-events.log'` inside the test.
Lines include `BUTTON down 1 160 240`, `BUTTON up 1 160 240`,
`KEY down F8 0`, `KEY up F8 0`, `MOVE 160 240` and `SCROLL dx dy`.
The last field on key events is the GDK modifier mask. Snapshot the byte
offset before each action. Print sanitized results to stdout. The lab
discards all files on exit.

## Setup

Use Bash and Linux x86-64 Docker with support for isolated bridge gateway
mode. Build the lab image from the repository root once.

```sh
docker build -t phenome-tailremote-lab:combined link/tests/lab
export LAB_IMAGE=phenome-tailremote-lab:combined
link/tests/lab/run.sh
```

Without LAB_IMAGE the runner uses the preinstalled Arch images
phenome-tailremote-web:local and phenome-tailremote-lab:6e6d. Image setup
and Go compilation need network access for dependencies. Tests run as UID
1000 without capabilities on a fresh internal bridge with a non-loopback
interface for ICE and no default route. TLS names resolve to loopback.
Source and release directories must be readable by the container user.
No host desktop socket, home, hardware device or Docker socket is mounted.

## Release validation

On checkouts with TR_CAPTURE_TEST_SWAY, only the disposable lab build
enables that option. It places the unguarded tailremote-capture-sway at
the adjacent worker path for positive desktop tests. Never ship it.
The default run also compiles the production target separately with the
option off and checks it rejects a missing login session. On older
checkouts the check uses an unreadable explicit login session.

```sh
LAB_RELEASE=/path/to/unpacked/release link/tests/lab/run.sh
```

This runs the production session check and pairing suite against the
supplied binaries. It skips the positive capture suite because a guarded
worker must refuse a desktop without logind. With a custom script,
LAB_RELEASE always uses the supplied worker as-is. Headless tests cannot
verify a real login, lock transitions or hardware capture.

## Production worker with simulated guards

Use this opt-in mode on checkouts with the production session guard.
Run from the repository root with the same Docker images as above.

```sh
LAB_GUARD=1 link/tests/lab/run.sh
LAB_GUARD=1 LAB_RELEASE=/path/to/unpacked/release link/tests/lab/run.sh
LAB_GUARD=1 link/tests/lab/run.sh "$PWD" tests/relay.cjs
LAB_GUARD=1 link/tests/lab/run.sh "$PWD" tests/chooser.cjs
```

The first command builds only the production capture target. The second
uses the supplied worker and host unchanged. Both check rejection without
a verified session before enabling the login preload, decode moving H.264
from the worker pipes, check that a simulated lock ends an active stream
with `session_locked`, and run the pairing suite.

The desktop is real headless Sway. Login and Hyprland lock state are
**simulated**. As in linux/tests/guard_lab.py, Sway's process listens on
the test IPC socket before exec so its kernel peer PID matches Wayland.
The lab answers `j/locked` and builds linux/tests/fake_login.c from the
harness checkout into /work/login.so outside the executable directory.
The positive worker tests and Node process inherit the preload, including
children they launch. Keep this fixture inside the disposable container.
This does not verify real logind, Hyprland lock notifications or hardware.

Custom scripts still run the unmocked rejection check and replace the
positive suites. Launch the host with its inherited environment. To lock
the simulated desktop from Node after streaming starts, use

```js
require('node:fs').writeFileSync(process.env.LAB_LOCK_FILE, 'locked')
```

Remove the file to simulate unlocking for a fresh session. A revoked
worker stays terminated. Run the standalone pipe and lock check with
`LAB_GUARD=1 link/tests/lab/run.sh "$PWD" /lab/guard.cjs`.

### Temporary display ownership

The chooser lab checks pinned denial for all three management commands and
a failed Hyprland inventory read on Sway. Real creation requires Hyprland.
The optional CMake target `test_output` (with `TR_BUILD_CAPTURE=ON` and
`BUILD_TESTING=ON`) exercises the lease against a disposable Hyprland guest.
It is deliberately excluded from CTest because it changes outputs and locks
the guest. Never run it on a workstation.

The guest needs a real unlocked Wayland login, a lock helper at
`/lab/guest-lock`, and pre-existing headless outputs named `TAILREMOTE`,
`LAB-UNRELATED` and `TAILREMOTE-00000000000000000000000000000000`.
Set `TR_DISPOSABLE_OUTPUT_GUEST=1` only inside that guest. Compare
`hyprctl -j monitors all` before and after the test. Each original ID, name,
mode, position and scale should survive unchanged. The only extra output
is the deliberate same-name replacement recorded in `/tmp/replacement`.
The test also covers repeat creation, portrait HiDPI, refused configuration,
lost acknowledgements, failed removal, retry and cleanup under lock.

### Held input on teardown

Run `test_input_release` only in a disposable Hyprland desktop guest.
It injects real left clicks and F8 keystrokes. Never run it on a workstation.
Configure the Linux build with `TR_BUILD_CAPTURE=ON` and `BUILD_TESTING=ON`,
then build the explicit `test_input_release` target. It is excluded from
the default build and CTest.

Inside the unlocked guest, focus the fullscreen GTK fixture from
`link/tests/lab/window.c` on the target output and redirect its stdout to
a fresh log. Run the probe from a separate shell that leaves focus on GTK,
substituting the guest output name and log path.

```bash
TR_DISPOSABLE_INPUT_GUEST=1 ./test_input_release HEADLESS-1 /tmp/gtk.log
```

Without the opt-in the probe exits 77 before connecting. Each of 24 cycles
requires GTK to observe both presses and both releases. The cycles alternate
between release-all, explicit releases and destruction with input held.
