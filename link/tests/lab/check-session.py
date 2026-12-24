"""A production worker must reject an unverified session before streaming."""
import json
import os
import struct
import subprocess
import sys

env = os.environ.copy()
if "--missing-login" in sys.argv:
    env.pop("XDG_SESSION_ID", None)
else:
    env["XDG_SESSION_ID"] = "42"
result = subprocess.run([sys.argv[1], "--display", "HEADLESS-1", "--control"],
                        env=env, input=b"", capture_output=True, timeout=5)
size, = struct.unpack(">I", result.stdout[:4])
assert result.returncode == 1
assert len(result.stdout) == size + 4 and result.stdout[4] == 1
assert json.loads(result.stdout[5:]) == {"t": "error", "code": "session_failed"}
print("PASS production worker rejected unverified session")
