"""Serve simulated Hyprland lock replies for the isolated Sway lab."""
import os
from pathlib import Path
import socket
import subprocess
import sys

if (not Path("/.dockerenv").exists() or os.getuid() == 0 or
        os.getenv("WLR_BACKENDS") != "headless" or os.getenv("LAB_GUARD") != "1"):
    sys.exit("Only run in the isolated headless Docker guard lab")

lock = Path(os.environ["LAB_LOCK_FILE"])
directory = Path(os.environ["XDG_RUNTIME_DIR"], "hypr", "fixture")
directory.mkdir(parents=True)
with socket.socket(socket.AF_UNIX) as ipc:
    ipc.bind(str(directory / ".socket.sock"))
    # As in linux/tests/guard_lab.py, listen in Sway's process before exec
    # so the kernel reports the same peer credentials on both sockets.
    sway = subprocess.Popen(["/work/sway", "-c", "/work/sway.conf"],
                            env={**os.environ, "LD_PRELOAD": "/work/notifier.so"},
                            pass_fds=(ipc.fileno(),), preexec_fn=ipc.listen)
    ipc.settimeout(.5)
    while sway.poll() is None:
        try:
            conn, _ = ipc.accept()
        except TimeoutError:
            continue
        with conn:
            conn.settimeout(.2)
            try:
                if conn.recv(64) == b"j/locked":
                    try:
                        lock.stat()
                    except FileNotFoundError:
                        conn.sendall(b'{"locked":false}')
                    else:
                        conn.sendall(b'{"locked":true}')
            except (TimeoutError, ConnectionError):
                pass
