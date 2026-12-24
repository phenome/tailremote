"""Exercise the worker over its pipes. Run --sway only inside an isolated lab."""
import json
import os
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

binary = sys.argv.pop(1)
sway = unittest.skipUnless("--sway" in sys.argv, "requires isolated Sway")


def read_record(child):
    size, = struct.unpack(">I", child.stdout.read(4))
    assert 1 <= size <= 4194304
    body = child.stdout.read(size)
    assert len(body) == size
    if body[0] == 1:
        return json.loads(body[1:])
    assert body[0] == 2
    return body[1:]


def send(child, **message):
    body = b"\x01" + json.dumps(message).encode()
    child.stdin.write(struct.pack(">I", len(body)) + body)
    child.stdin.flush()


def wait_events(log, start, *expected):
    deadline = time.monotonic() + 1
    while True:
        events = log.read_text()[start:]
        if all(event in events for event in expected):
            return
        if time.monotonic() >= deadline:
            raise AssertionError(f"Expected {expected!r}, observed {events!r}")
        time.sleep(.01)


def hold_input(child):
    log = Path(os.environ["LAB_EVIDENCE"], "fixture-events.log")
    start = log.stat().st_size
    Path("/work/check-input").touch()
    wait_events(log, start, "INPUT ready\n")
    send(child, t="move", x=.25, y=.5)
    send(child, t="button", button=0, down=True)
    wait_events(log, start, "BUTTON down 1 160 240\n")
    send(child, t="key", code="F8", down=True, mods=0)
    wait_events(log, start, "KEY down F8 ")
    return log, log.stat().st_size


def check_released(log, start):
    wait_events(log, start, "BUTTON up 1 ", "KEY up F8 ")


class Worker(unittest.TestCase):
    def launch(self, *args, **kwargs):
        child = subprocess.Popen([binary, *args], stdin=subprocess.PIPE,
                                 stdout=subprocess.PIPE, **kwargs)
        self.addCleanup(child.__exit__, None, None, None)
        self.addCleanup(lambda: child.kill() if child.poll() is None else None)
        return child

    def failure(self, child, code):
        result = read_record(child)
        while isinstance(result, bytes):
            result = read_record(child)
        self.assertEqual(result, {"t": "error", "code": code})
        self.assertNotEqual(child.wait(2), 0)
        self.assertEqual(child.stdout.read(), b"")

    def test_no_compositor(self):
        child = self.launch("--display", "DP-1", env={"WAYLAND_DISPLAY": "/nonexistent/socket"})
        self.failure(child, "display_failed")

    @sway
    def test_no_implicit_socket(self):
        env = dict(os.environ, WAYLAND_SOCKET="1")
        child = self.launch("--display", "HEADLESS-1", env=env)
        self.failure(child, "display_failed")

    @sway
    def test_backpressure(self):
        for action in ("invalid", "eof", "stall"):
            with self.subTest(action=action):
                child = self.launch("--display", "HEADLESS-1", pipesize=4096)
                self.assertEqual(read_record(child), {"t": "started"})
                time.sleep(.25)
                if action == "invalid":
                    send(child, t="quality", fps=-1, bps=500000)
                elif action == "eof":
                    child.stdin.close()
                # Do not free pipe space for an error path to drain media.
                self.assertEqual(child.wait(6 if action == "stall" else 2), int(action != "eof"))
                data = child.stdout.read()
                self.assertEqual(data[4], 2)
                size, = struct.unpack(">I", data[:4])
                if size + 4 > len(data):
                    self.assertEqual(len(data), 4096)
                elif action == "eof":
                    self.assertEqual(len(data), size + 4)
                else:
                    code = "protocol_failed" if action == "invalid" else "write_failed"
                    status = data[size+4:]
                    self.assertEqual(status[4], 1)
                    self.assertEqual(struct.unpack(">I", status[:4])[0], len(status) - 4)
                    self.assertEqual(json.loads(status[5:]), {"t": "error", "code": code})

    @sway
    def test_disconnect_with_backlog(self):
        child = self.launch("--display", "HEADLESS-1", "--control")
        self.assertEqual(read_record(child), {"t": "started"})
        read_record(child)
        log, start = hold_input(child)
        child.send_signal(signal.SIGSTOP)
        os.waitpid(child.pid, os.WUNTRACED)
        for _ in range(8):
            send(child, t="key", code="F9", down=True, mods=0)
            send(child, t="key", code="F9", down=False, mods=0)
        child.stdin.close()
        child.send_signal(signal.SIGCONT)
        self.assertEqual(child.wait(2), 1)
        check_released(log, start)
        self.assertNotIn("F9", log.read_text()[start:])

    @sway
    def test_decode(self):
        child = self.launch("--display", "HEADLESS-1")
        self.assertEqual(read_record(child), {"t": "started"})
        frames = [read_record(child) for _ in range(4)]
        self.assertEqual([struct.unpack(">I", f[:4])[0] for f in frames], [1, 2, 3, 4])
        with tempfile.TemporaryDirectory() as tmp:
            stream, raw = Path(tmp, "stream.264"), Path(tmp, "out.yuv")
            stream.write_bytes(b"".join(f[13:] for f in frames))
            subprocess.run(["h264dec", stream, raw], check=True, capture_output=True)
            size = 640 * 480 * 3 // 2
            pixels = raw.read_bytes()
            self.assertEqual(len(pixels), 4 * size)
            self.assertNotEqual(pixels[:size], pixels[-size:])

    @sway
    def test_lost_output(self):
        self.failure(self.launch("--display", "missing"), "display_failed")
        subprocess.run(["swaymsg", "create_output"], check=True, stdout=subprocess.DEVNULL)
        outputs = json.loads(subprocess.check_output(["swaymsg", "-rt", "get_outputs"]))
        target, = [o["name"] for o in outputs if o["name"] != "HEADLESS-1"]
        try:
            child = self.launch("--display", target)
            self.assertEqual(read_record(child), {"t": "started"})
            read_record(child)
            time.sleep(0.8)  # the empty second output is static
            send(child, t="idr")
            for _ in range(10):
                if read_record(child)[12] == 1:
                    break
            else:
                self.fail("no IDR on a static output")
        finally:
            subprocess.run(["swaymsg", "output", target, "unplug"], check=True,
                           stdout=subprocess.DEVNULL)
        self.failure(child, "display_failed")

    @sway
    def test_lock_state_unreadable(self):
        child = self.launch("--display", "HEADLESS-1", env=dict(os.environ, XDG_SESSION_ID="42"))
        self.failure(child, "session_failed")

    @sway
    def test_invalid_commands(self):
        for data in (b"\x00" * 4, struct.pack(">I", 4194305), b"\x00\x00",
                     b"\x00\x00\x00\x02\x02x"):
            child = self.launch("--display", "HEADLESS-1")
            self.assertEqual(read_record(child), {"t": "started"})
            read_record(child)
            child.stdin.write(data)
            if len(data) < 4:
                child.stdin.close()
            else:
                child.stdin.flush()
            self.failure(child, "protocol_failed")
        for msg in (dict(t="move", x=1.01, y=0), dict(t="wheel", dx=0, dy=1001),
                    dict(t="button", button=5, down=True), dict(t="button", button=0, down=1),
                    dict(t="key", code="Bogus", down=True, mods=0),
                    dict(t="key", code="KeyA", down=True, mods=16),
                    dict(t="quality", fps=0, bps=500000), dict(t="idr", extra=True),
                    dict(t="hello")):
            child = self.launch("--display", "HEADLESS-1", "--control")
            self.assertEqual(read_record(child), {"t": "started"})
            read_record(child)
            send(child, **msg)
            self.failure(child, "protocol_failed")

    @sway
    def test_view_only(self):
        child = self.launch("--display", "HEADLESS-1")
        self.assertEqual(read_record(child), {"t": "started"})
        read_record(child)
        send(child, t="key", code="F9", down=True, mods=0)
        self.failure(child, "control_denied")

    @sway
    def test_release(self):
        for action in ("release", "eof", "signal"):
            child = self.launch("--display", "HEADLESS-1", "--control")
            self.assertEqual(read_record(child), {"t": "started"})
            read_record(child)
            log, start = hold_input(child)
            if action != "release":
                if action == "signal":
                    child.terminate()
                else:
                    child.stdin.close()
                self.assertEqual(child.wait(2), 0)
            else:
                send(child, t="release")
            check_released(log, start)
            if action == "release":
                child.stdin.close()
                self.assertEqual(child.wait(2), 0)

    @sway
    def test_quality_and_idr(self):
        child = self.launch("--display", "HEADLESS-1")
        self.assertEqual(read_record(child), {"t": "started"})
        read_record(child)
        for request in [dict(t="quality", fps=15, bps=900000), dict(t="idr")]:
            send(child, **request)
            for _ in range(5):
                frame = read_record(child)
                self.assertIsInstance(frame, bytes)
                if frame[12] == 1:
                    break
            else:
                self.fail("no keyframe")

    @sway
    def test_video(self):
        child = self.launch("--display", "HEADLESS-1")
        self.assertEqual(read_record(child), {"t": "started"})
        frame = read_record(child)
        seq, pts, flags = struct.unpack(">IQB", frame[:13])
        self.assertEqual((seq, flags), (1, 1))
        self.assertGreater(pts, 0)
        types = [nal[0] & 31 for nal in frame[13:].split(b"\0\0\1")[1:]]
        self.assertIn(7, types)
        self.assertIn(8, types)
        self.assertIn(5, types)
        child.stdin.close()
        self.assertEqual(child.wait(2), 0)


if __name__ == "__main__":
    if "--sway" in sys.argv:
        if os.getenv("WLR_BACKENDS") != "headless" or not Path("/.dockerenv").exists():
            sys.exit("Only run in an isolated headless Docker lab")
        sys.argv.remove("--sway")
    unittest.main()
