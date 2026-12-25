#!/bin/bash
# Build only committed source. No desktop, credentials or writable checkout.
set -euo pipefail
cd "$(dirname "$0")/../.."
sha=$(git rev-parse HEAD)
out=${1:-$HOME/devel/tailremote-releases/$sha}
[[ $out = /* && ! -e $out ]] || { echo 'Supply a new absolute output directory' >&2; exit 1; }
web=${WEB_IMAGE:-phenome-tailremote-web:local}
lab=${LAB_IMAGE:-phenome-tailremote-lab:6e6d}
volume=$(docker volume create)
name=tailremote-release-$$-$RANDOM
cleanup() {
  docker rm -f "$name" >/dev/null 2>&1 || true
  docker volume rm "$volume" >/dev/null
}
trap cleanup EXIT
trap 'exit 1' INT TERM
run=(docker run --name "$name" --rm --pull=never --security-opt no-new-privileges --mount "type=volume,src=$volume,dst=/out,volume-nocopy")
"${run[@]}" --network none --user 0 --cap-drop ALL --cap-add CHOWN "$web" chown 1000:1000 /out
run+=(--user 1000:1000 --cap-drop ALL --workdir /out)
git archive "$sha" README.md LICENSE THIRD_PARTY_LICENSES.md link viewer web linux shared tailrtc | "${run[@]}" -i --network none "$web" \
  bash -ec 'mkdir src; tar xf - -C src'
"${run[@]}" "$web" bash src/link/release/web.sh "$sha"
run+=(--network none)
"${run[@]}" "$lab" bash src/link/release/package.sh "$sha" "$(git show -s --format=%ct "$sha")"
"${run[@]}" "$lab" bash src/link/release/check.sh "$sha"
mkdir -p "$(dirname "$out")"
mkdir "$out"
"${run[@]}" "$web" bash -ec 'tar cf - viewer *.tar.gz SHA256SUMS RELEASE.md' | tar xf - -C "$out"
echo "$out"
