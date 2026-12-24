"""Give the fake IPC listener and the Wayland socket the same kernel peer PID."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

if os.getenv("WLR_BACKENDS") != "headless" or not Path("/.dockerenv").exists():
    sys.exit("Only run in an isolated headless Docker lab")

with tempfile.TemporaryDirectory(dir="/work") as runtime, socket.socket(socket.AF_UNIX) as ipc:
    os.environ.update(XDG_RUNTIME_DIR=runtime, HYPRLAND_INSTANCE_SIGNATURE="fixture")
    directory = Path(runtime, "hypr", "fixture")
    directory.mkdir(parents=True)
    ipc.bind(str(directory / ".socket.sock"))
    # listen(2) records credentials. Keep the descriptor here to serve queries.
    sway = subprocess.Popen(["/work/sway", "-c", "/work/sway.conf"],
                            pass_fds=(ipc.fileno(),), preexec_fn=ipc.listen)
    window = None
    try:
        for _ in range(100):
            displays = [p for p in Path(runtime).glob("wayland-*") if p.is_socket()]
            if displays:
                break
            time.sleep(.02)
        os.environ.update(WAYLAND_DISPLAY=displays[0].name, LAB_IPC=str(ipc.fileno()))
        os.environ["SWAYSOCK"] = str(next(Path(runtime).glob("sway-ipc.*.sock")))
        with open("/work/evidence/fixture-events.log", "w") as log:
            window = subprocess.Popen(["/work/window"], stdout=log,
                                      env=dict(os.environ, GDK_BACKEND="wayland"))
        for _ in range(100):
            if Path("/work/ready").exists():
                break
            time.sleep(.05)
        else:
            sys.exit("GTK fixture did not draw at 640x480")
        subprocess.run([sys.executable, str(Path(__file__).with_name("test_capture_worker.py")),
                        sys.argv[1] + "-sway", "--sway", "-v"], timeout=45, check=True)
        subprocess.run([sys.executable, str(Path(__file__).with_name("test_capture_guard.py")),
                        *sys.argv[1:]], pass_fds=(ipc.fileno(),), timeout=20, check=True)
    finally:
        if window:
            window.terminate()
            window.wait(2)
        sway.terminate()
        sway.wait(2)
