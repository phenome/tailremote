# Isolated desktop lab

From the repository root, run each suite against the working tree, including
uncommitted changes. Each invocation creates a fresh isolated desktop.

```sh
link/tests/lab/run.sh
link/tests/lab/run.sh "$PWD" tests/relay.cjs
link/tests/lab/run.sh "$PWD" tests/direct.cjs
```

The first argument defaults to the harness checkout. With no second argument
the lab runs the capture worker suite and the original pairing suite.
A supplied script replaces both suites. It runs as
`node tests/relay.cjs "$bin"` from `/src/link` with Playwright Core,
`/usr/bin/chromium`, `PIN`, `SSL_CERT_FILE` and the live private TLS fixture
as in tests/viewer.cjs. Start your own host. The writable directory in
`process.argv[2]` contains host, tailremote-capture, probe, fixture and viewer/.
Set LAB_RELEASE to a local directory containing host and tailremote-capture
to substitute those executables. Include viewer/ to substitute static files too.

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
