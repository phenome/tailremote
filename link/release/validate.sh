#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../.."
source link/release/version.sh
sha=$(git rev-parse HEAD)
out=$(cd "${1:-$HOME/devel/tailremote-releases/$sha}" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
trap 'exit 1' INT TERM
docker run --rm --pull=never --network none --user 1000:1000 --cap-drop ALL \
  --security-opt no-new-privileges -v "$out:/out:ro" -v "$PWD/link/release:/check:ro" \
  -v "$PWD/web:/web:ro" -v "$PWD/README.md:/README.md:ro" \
  "${LAB_IMAGE:-phenome-tailremote-lab:6e6d}" bash /check/check.sh "$sha" /README.md /web
tar xzf "$out/$name.tar.gz" -C "$tmp"
export LAB_RELEASE="$tmp/$name" LAB_GUARD=1
cp -R "$out/viewer" "$LAB_RELEASE/"
link/tests/lab/run.sh
link/tests/lab/run.sh "$PWD" tests/direct.cjs
link/tests/lab/run.sh "$PWD" tests/relay.cjs
link/tests/lab/run.sh "$PWD" tests/chooser.cjs
