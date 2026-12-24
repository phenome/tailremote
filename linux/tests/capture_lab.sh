#!/bin/bash
# Run in a disposable Docker container with the lab fixture mounted read-only.
set -euo pipefail
test -f /.dockerenv && test "$(id -u)" != 0 || exit 1
export HOME=/work/home LAB_EVIDENCE=/work/evidence
mkdir -m700 "$HOME" "$LAB_EVIDENCE"
cmake -S /src/linux -B /work/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DTR_BUILD_CAPTURE=ON -DTR_CAPTURE_TEST_SWAY=ON > "$LAB_EVIDENCE/config.log"
cmake --build /work/build --target tailremote-capture tailremote-capture-sway -j6 \
    > "$LAB_EVIDENCE/build.log" || { cat "$LAB_EVIDENCE/build.log"; exit 1; }
gcc -shared -fPIC -o /work/login.so /src/linux/tests/fake_login.c -lsystemd
gcc -Wall -o /work/window /lab/window.c $(pkg-config --cflags --libs gtk+-3.0)
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
echo 'output HEADLESS-1 mode 640x480' >/work/sway.conf
cp /usr/bin/sway /work/sway
timeout 80 python /src/linux/tests/guard_lab.py /work/build/tailremote-capture -v
