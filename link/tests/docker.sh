#!/bin/bash
# Build with a network, then run the unmodified binaries offline as builder.
set -euo pipefail
cd "$(dirname "$0")/../.."
image=phenome-tailremote-web:local
out=$(mktemp -d)
cleanup() {
  docker run --rm --network none --user 0 -v "$out:/out" "$image" rm -rf /out/pair
  rmdir "$out"
}
trap cleanup EXIT
opts=(--rm --pull=never --security-opt no-new-privileges --shm-size=512m
      -v "$PWD:/src:ro" -v "$out:/out" -w /src/link)
docker run "${opts[@]}" --user 0 --network none "$image" bash -ec '
  chmod 711 /out
  install -d -o builder -g builder /out/pair
'
docker run "${opts[@]}" --cap-drop ALL "$image" bash -ec '
  ./build.sh /out/pair
  tags=$(cat "$(go list -m -f "{{.Dir}}" github.com/tailscale/tailcat)/build-tags.txt"),ts_omit_ssh
  go build -trimpath -tags "$tags" -o /out/pair/fixture ./tests/fixture
  go build -trimpath -tags "$tags" -o /out/pair/probe ./tests/probe
'
docker run "${opts[@]}" --network none --cap-drop ALL \
  --add-host tailcat.dev:127.0.0.1 --add-host derp1.ipn.dev:127.0.0.1 \
  --add-host phenome.github.io:127.0.0.1 "$image" timeout 120 tests/run.sh /out/pair
