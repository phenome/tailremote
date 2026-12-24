#!/bin/bash
# Hook for the isolated Sway harness. The caller owns the compositor and fixture.
set -euo pipefail
: "${LAB_EVIDENCE:?requires the isolated Sway lab}"
cmake -S /src/linux -B /work/build -DTR_BUILD_CAPTURE=ON >> "$LAB_EVIDENCE/build.log"
cmake --build /work/build --target tailremote-capture -j 6 >> "$LAB_EVIDENCE/build.log"
timeout 30 python /src/linux/tests/test_capture_worker.py /work/build/tailremote-capture --sway -v \
    2>&1 | tee "$LAB_EVIDENCE/capture.log"
