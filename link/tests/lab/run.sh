#!/bin/bash
set -euo pipefail
lab=$(cd "$(dirname "$0")" && pwd)
src=$(cd "${1:-$lab/../../..}" && pwd)
web=${LAB_IMAGE:-phenome-tailremote-web:local}
desktop=${LAB_IMAGE:-phenome-tailremote-lab:6e6d}
name=tailremote-lab-$$-$RANDOM
volume=$(docker volume create)
cleanup() {
  docker rm -f "$name" >/dev/null 2>&1 || true
  docker network rm "$name" >/dev/null 2>&1 || true
  docker volume rm "$volume" >/dev/null
}
trap cleanup EXIT
trap 'exit 1' INT TERM
opts=(--name "$name" --rm --pull=never --security-opt no-new-privileges
      -v "$volume:/work" -v "$lab:/lab:ro" -v "$src/link:/src/link:ro"
      -v "$src/viewer:/src/viewer:ro" -v "$src/web:/src/web:ro" -w /src/link)
docker run "${opts[@]}" --network none --user 0 "$web" chown 1000:1000 /work
opts+=(--user 1000:1000 --cap-drop ALL)
docker run "${opts[@]}" "$web" bash /lab/build.sh
docker network create --internal -o com.docker.network.bridge.gateway_mode_ipv4=isolated "$name" >/dev/null
if [[ -n ${LAB_RELEASE:-} ]]; then
  opts+=(-v "$(cd "$LAB_RELEASE" && pwd):/release:ro")
fi
if [[ ${LAB_GUARD:-0} == 1 ]]; then
  opts+=(-e LAB_GUARD=1 -v "$lab/../../../linux/tests/fake_login.c:/fake_login.c:ro")
fi
docker run "${opts[@]}" --network "$name" --shm-size=512m \
  -v "$src/tailrtc:/src/tailrtc:ro" -v "$src/shared:/src/shared:ro" \
  -v "$src/linux:/src/linux:ro" --add-host tailcat.dev:127.0.0.1 \
  --add-host derp1.ipn.dev:127.0.0.1 --add-host phenome.github.io:127.0.0.1 \
  "$desktop" timeout 240 bash /lab/desktop.sh "${2:-}"
