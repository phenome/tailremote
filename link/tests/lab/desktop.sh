#!/bin/bash
set -euo pipefail
# Require an ICE interface and refuse any default IPv4 route.
awk '$1 == "eth0" { bridge=1 } $2 == "00000000" { gateway=1 } END { exit !bridge || gateway }' /proc/net/route ||
  { echo "Expected an internal Docker bridge without a default route" >&2; exit 1; }
export HOME=/work/home XDG_RUNTIME_DIR=/work/runtime LAB_EVIDENCE=/work/evidence
mkdir -m700 "$HOME" "$XDG_RUNTIME_DIR" "$LAB_EVIDENCE"
bin=/work/bin
build_worker() {
  cmake -S /src/linux -B "$1" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DTR_BUILD_CAPTURE=ON "${@:3}" >"$1-config.log"
  cmake --build "$1" --target "$2" -j6 >"$1-build.log" ||
    { cat "$1-build.log"; exit 1; }
}

# Older checkouts allow standalone Sway by default.
test_flags=()
worker=tailremote-capture
session_args=()
if grep -q TR_CAPTURE_TEST_SWAY /src/linux/CMakeLists.txt; then
  if [[ ${LAB_GUARD:-0} != 1 ]]; then
    test_flags=(-DTR_CAPTURE_TEST_SWAY=ON)
    worker=tailremote-capture-sway
  fi
  session_args=(--missing-login)
fi
if [[ -d /release ]]; then
  install /release/{host,tailremote-capture} "$bin"
  if [[ $1 == tests/chooser.cjs ]]; then install /release/{tailremote,tailremote-host} "$bin"; fi
  if [[ -d /release/viewer ]]; then
    mv "$bin/viewer" /work/source-viewer
    cp -r /release/viewer "$bin/"
  fi
else
  build_worker /work/build "$worker" "${test_flags[@]}"
  cp "/work/build/$worker" "$bin/tailremote-capture"
  if [[ $1 == tests/chooser.cjs ]]; then
    bash tests/host.sh "$bin/tailremote"
    cmake --build /work/build --target tailremote -j6 >/work/native.log || { tail -40 /work/native.log; exit 1; }
    cp /work/build/tailremote "$bin/tailremote-host"
  fi
fi
gcc -Wall -o /work/window /lab/window.c $(pkg-config --cflags --libs gtk+-3.0)
export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1
echo 'output HEADLESS-1 mode 640x480' >/work/sway.conf
# Drop the file capabilities on Arch’s packaged compositor.
cp /usr/bin/sway /work/sway
if [[ ${LAB_GUARD:-0} == 1 ]]; then
  echo "LAB_GUARD: production worker with simulated login and Hyprland IPC on headless Sway"
  gcc -shared -fPIC -o /work/login.so /fake_login.c -lsystemd
  export LAB_LOCK_FILE=/work/runtime/locked
  xml=/src/linux/protocols/hyprland-lock-notify-v1.xml
  wayland-scanner server-header "$xml" /work/notifier.h
  wayland-scanner private-code "$xml" /work/notifier.c
  gcc -shared -fPIC -I/work -o /work/notifier.so /lab/notifier.c /work/notifier.c -lwayland-server -ldl
  python /lab/guard.py >/work/sway.log 2>&1 &
else
  /work/sway -c /work/sway.conf >/work/sway.log 2>&1 &
fi
for i in {1..100}; do
  sockets=("$XDG_RUNTIME_DIR"/sway-ipc.*.sock)
  displays=("$XDG_RUNTIME_DIR"/wayland-*)
  [[ -S ${sockets[0]} && -S ${displays[0]} ]] && break
  sleep .05
done
export SWAYSOCK=${sockets[0]} WAYLAND_DISPLAY=${displays[0]##*/}
swaymsg -t get_outputs >/work/outputs.json || { cat /work/sway.log; exit 1; }
GDK_BACKEND=wayland /work/window >"$LAB_EVIDENCE/fixture-events.log" &
for i in {1..100}; do
  [[ -e /work/ready ]] && break
  sleep .05
done
test -e /work/ready || { echo "GTK fixture did not draw at 640x480" >&2; exit 1; }
if [[ ${LAB_GUARD:-0} == 1 ]]; then
  # No preload or compositor signature for the ordinary fail-closed check.
  python /lab/check-session.py "$bin/tailremote-capture" --missing-login
  export HYPRLAND_INSTANCE_SIGNATURE=fixture
  if [[ $1 == tests/chooser.cjs ]]; then
    LD_PRELOAD=/work/login.so timeout 8 python /lab/bridge.py "$bin/tailremote-host" missing
  fi
  touch /work/enable-notifier
  for i in {1..100}; do [[ -e /work/enable-notifier ]] || break; sleep .02; done
  test ! -e /work/enable-notifier
  if [[ $1 == tests/chooser.cjs ]]; then
    LD_PRELOAD=/work/login.so timeout 12 python /lab/bridge.py "$bin/tailremote-host" sticky
  fi
  # With the IPC socket available, the real missing login must still veto capture.
  python /lab/check-session.py "$bin/tailremote-capture" --missing-login
  if [[ -z $1 ]]; then
    LD_PRELOAD=/work/login.so timeout 45 python ../linux/tests/test_capture_worker.py \
      "$bin/tailremote-capture" --sway -v Worker.test_video Worker.test_decode
  fi
elif [[ -z $1 ]]; then
  production=$bin/tailremote-capture
  if [[ ! -d /release && ${#test_flags[@]} -gt 0 ]]; then
    build_worker /work/production tailremote-capture
    production=/work/production/tailremote-capture
  fi
  python /lab/check-session.py "$production" "${session_args[@]}"
  if [[ ! -d /release ]]; then
    timeout 45 python ../linux/tests/test_capture_worker.py "$bin/tailremote-capture" --sway -v
  fi
fi
if [[ -z $1 ]]; then
  bash tests/host.sh "$bin/host"
fi
export NODE_PATH=/work/node_modules PATH=/work:$PATH
if [[ -z $1 && ! -d /release && -x /work/host.test ]]; then
  /work/host.test -test.v
  /work/wire.test -test.v
  LD_LIBRARY_PATH=/work/lib node --test tests/*.test.cjs
fi
export SSL_CERT_FILE="$bin/cert.pem"
PIN=$(cd "$bin" && openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 \
  -nodes -days 1 -subj /CN=tailcat.dev \
  -addext "subjectAltName=DNS:tailcat.dev,DNS:derp1.ipn.dev,DNS:phenome.github.io" \
  -keyout key.pem -out cert.pem && openssl x509 -in cert.pem -pubkey -noout | \
  openssl pkey -pubin -outform der | openssl dgst -sha256 -binary | openssl base64)
export PIN
(cd "$bin" && exec ./fixture) &
pid=$!
trap 'kill "$pid"' EXIT
curl -fsS --retry 3 --retry-connrefused --cacert "$SSL_CERT_FILE" https://tailcat.dev/derpmap.json >/dev/null
if [[ ${LAB_GUARD:-0} == 1 ]]; then
  export LD_PRELOAD=/work/login.so
  if [[ -z $1 ]]; then
    LD_LIBRARY_PATH=/work/lib node /lab/guard.cjs "$bin"
  fi
fi
LD_LIBRARY_PATH=/work/lib node "${1:-tests/viewer.cjs}" "$bin"
if [[ -z $1 ]]; then
  test ! -s "$bin/stdout" && test ! -s "$bin/stderr"
fi
if [[ $1 == tests/chooser.cjs && ${LAB_GUARD:-0} == 1 ]]; then
  gcc -Wall -shared -fPIC -o /work/fault.so /lab/capture_fault.c -lwayland-client -ldl
  timeout 20 python /lab/bridge.py "$bin/tailremote-host" loss
fi
if [[ $1 == tests/chooser.cjs && ! -d /release ]]; then
  cmake --build /work/build --target test_input_release -j6 >/work/input-build.log
  swaymsg -q focus output HEADLESS-1
  TR_DISPOSABLE_INPUT_GUEST=1 /work/build/test_input_release HEADLESS-2 \
    "$LAB_EVIDENCE/fixture-events.log" --remove
  echo 'PASS text and keys suppressed after bound output removal'
fi
if [[ $1 == tests/chooser.cjs ]]; then
  timeout 30 python /lab/bridge.py "$bin/tailremote-host" capacity
fi
