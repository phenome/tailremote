#!/bin/bash
# Run from the repository root in a disposable, device-free lab container.
set -eu
export XDG_RUNTIME_DIR=$(mktemp -d)
trap 'rm -rf "$XDG_RUNTIME_DIR"' EXIT
compile() {
  cc -std=gnu11 -Wall -Wextra -Werror -Ilinux/include -Ishared -Itailrtc/include -Ilinux/src/host \
  linux/tests/test_private_audio.c linux/src/host/private_audio.c shared/TailOpus.c \
  "$@" \
  -lm -pthread -lcrypto -ljansson -o "$XDG_RUNTIME_DIR/probe"
}
compile
"$XDG_RUNTIME_DIR/probe" absent
compile -DTAILREMOTE_HAS_PIPEWIRE=1 $(pkg-config --cflags --libs libpipewire-0.3)
dbus-run-session -- bash -eu <<'LAB'
ulimit -c 0
probe=$XDG_RUNTIME_DIR/probe
"$probe" daemon_down
pipewire >"$XDG_RUNTIME_DIR/pw.log" 2>&1 & daemon=$!
wireplumber >"$XDG_RUNTIME_DIR/wp.log" 2>&1 & manager=$!
trap 'kill "$manager" "$daemon" 2>/dev/null || true; wait || true' EXIT
sleep .7
"$probe" absent
pw-cli create-node adapter '{ factory.name=support.null-audio-sink node.name=test media.class=Audio/Sink object.linger=true audio.position=[ FL FR ] }'
sleep .5
rc=0
for fault in pause registry sync timeout connect starved cancel; do
    "$probe" "$fault" || { echo "$fault failed"; rc=1; }
done
exit "$rc"
LAB
