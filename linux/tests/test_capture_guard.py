"""Exercise the production worker against an isolated desktop and fake login service."""
import os
from pathlib import Path
import signal
import socket
import threading
import time
import subprocess
import sys
import unittest

from test_capture_worker import binary, check_released, hold_input, read_record


class Guard(unittest.TestCase):
    def setUp(self):
        self.reply = b'{"locked":true}'
        self.ipc = socket.fromfd(int(os.environ["LAB_IPC"]), socket.AF_UNIX, socket.SOCK_STREAM)
        self.ipc.settimeout(.05)
        self.stop = threading.Event()
        self.requests = []
        thread = threading.Thread(target=self.serve, daemon=True)
        thread.start()
        self.addCleanup(self.ipc.close)
        self.addCleanup(thread.join, 1)
        self.addCleanup(self.stop.set)

    def serve(self):
        while not self.stop.is_set():
            try:
                conn, _ = self.ipc.accept()
            except TimeoutError:
                continue
            with conn:
                conn.settimeout(.3)
                try:
                    self.requests.append(conn.recv(64))
                    if self.reply is None:
                        self.stop.wait(.5)
                    else:
                        conn.sendall(self.reply)
                except OSError:
                    pass

    def launch(self, **env):
        child = subprocess.Popen([binary, "--display", "HEADLESS-1", "--control"],
                                 stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 env={**os.environ, "LD_PRELOAD": "/work/login.so", **env})
        self.addCleanup(child.__exit__, None, None, None)
        self.addCleanup(lambda: child.kill() if child.poll() is None else None)
        return child

    def denied(self, code, **env):
        child = self.launch(**env)
        self.assertEqual(read_record(child), {"t": "error", "code": code})
        self.assertEqual(child.wait(2), 1)
        self.assertEqual(child.stdout.read(), b"")

    def test_compositor_locked(self):
        self.denied("session_locked")
        self.assertEqual(self.requests, [b"j/locked"])

    def test_invalid_reply(self):
        for reply in (b"", b"unknown request", b'{"locked":', b'{"locked":"false"}',
                      b'{"locked":0}', b'{"locked":false,"locked":false}',
                      b'{"locked":false,"extra":1}', b'{"locked":false}x',
                      b'{"locked":false}\x00', b'{"locked":false}' + b" " * 257, None):
            with self.subTest(reply=reply):
                self.reply = reply
                self.denied("session_failed")

    def test_login_veto(self):
        self.reply = b'{"locked":false}'
        for login in ("locked", "inactive", "failed", "conflict", "foreign", "remote", "tty"):
            with self.subTest(login=login):
                self.denied("session_locked" if login in ("locked", "inactive")
                            else "session_failed", LAB_LOGIN=login)
        self.denied("session_failed", XDG_SESSION_ID="43")
        self.denied("session_failed", HYPRLAND_INSTANCE_SIGNATURE="")

    def test_ambiguous_or_unrelated_scope(self):
        self.reply = b'{"locked":false}'
        for login in ("ambiguous", "unrelated"):
            self.denied("session_failed", XDG_SESSION_ID="42", LAB_LOGIN=login)

    def test_other_compositor(self):
        directory = Path(os.environ["XDG_RUNTIME_DIR"], "hypr", "other")
        directory.mkdir()
        with socket.socket(socket.AF_UNIX) as other:
            other.bind(str(directory / ".socket.sock"))
            other.listen()
            self.denied("session_failed", HYPRLAND_INSTANCE_SIGNATURE="other")
            other.settimeout(.5)
            conn, _ = other.accept()
            with conn:
                self.assertEqual(conn.recv(64), b"")

    def test_lock_releases_input(self):
        self.reply = b'{"locked":false}'
        child = self.launch()
        self.assertEqual(read_record(child), {"t": "started"})
        read_record(child)
        log, start = hold_input(child)
        self.reply = b'{"locked":true}'
        self.assertEqual(child.wait(1), 1)
        check_released(log, start)

    def test_app_scopes(self):
        self.reply = b'{"locked":false}'
        for login in ("scope", "app"):
            with self.subTest(login=login):
                child = self.launch(LAB_LOGIN=login, XDG_SESSION_ID="42")
                self.assertEqual(read_record(child), {"t": "started"})
                child.stdin.close()
                self.assertEqual(child.wait(2), 0)

    def test_lost_ipc(self):
        self.reply = b'{"locked":false}'
        child = self.launch()
        self.assertEqual(read_record(child), {"t": "started"})
        read_record(child)
        self.reply = None
        self.assertEqual(child.wait(1), 1)

    def test_socket_replaced(self):
        self.reply = b'{"locked":false}'
        child = self.launch()
        self.assertEqual(read_record(child), {"t": "started"})
        path = Path(self.ipc.getsockname())
        saved = path.with_suffix(".saved")
        path.rename(saved)
        try:
            with socket.socket(socket.AF_UNIX) as other:
                other.bind(str(path))
                other.listen()
                self.assertEqual(child.wait(1), 1)
        finally:
            saved.replace(path)

    def test_fatal_partial_frame(self):
        self.reply = b'{"locked":false}'
        for action in ("invalid", "truncated", "stall"):
            with self.subTest(action=action):
                child = self.launch(LAB_LOGIN="pause")
                self.assertEqual(read_record(child), {"t": "started"})
                os.waitpid(child.pid, os.WUNTRACED)
                if action == "invalid":
                    child.stdin.write(b"\x00" * 4)
                    child.stdin.flush()
                elif action == "stall":
                    time.sleep(5.1)  # The frame write deadline expires mid-record.
                else:
                    child.stdin.write(b"\x00")
                    child.stdin.close()
                child.send_signal(signal.SIGCONT)
                self.assertEqual(child.wait(2), 1)
                data = child.stdout.read()
                self.assertEqual(len(data), 8)
                self.assertEqual(data[4], 2)

    def test_revoke_partial_frame(self):
        self.reply = b'{"locked":false}'
        child = self.launch(LAB_LOGIN="partial")
        self.assertEqual(read_record(child), {"t": "started"})
        self.assertEqual(child.wait(2), 1)
        data = child.stdout.read()
        self.assertEqual(len(data), 8)
        self.assertEqual(data[4], 2)

    def test_no_login(self):
        with subprocess.Popen([binary, "--display", "HEADLESS-1"], stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE) as child:
            self.assertEqual(read_record(child), {"t": "error", "code": "session_failed"})
            self.assertEqual(child.wait(2), 1)
            self.assertEqual(child.stdout.read(), b"")


if __name__ == "__main__":
    if os.getenv("WLR_BACKENDS") != "headless" or not os.path.exists("/.dockerenv"):
        sys.exit("Only run in an isolated headless Docker lab")
    unittest.main()
