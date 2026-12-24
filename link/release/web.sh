#!/bin/bash
set -euo pipefail
cd /out/src/link
./build.sh /out
cd /out/viewer
touch .nojekyll
cp /out/src/LICENSE LICENSE.txt
sed -i "s|https://github.com/phenome/tailremote\"|https://github.com/phenome/tailremote/tree/$1\"|" index.html
sed -i 's@</footer>@<a href="./LICENSE.txt">License</a><a href="./NOTICES.txt">Notices</a></footer>@' index.html
cd /out/src/link
tags=$(cat "$(go list -m -f '{{.Dir}}' github.com/tailscale/tailcat)/build-tags.txt"),ts_omit_ssh
deps() {
  go list -tags "$tags" -deps -f '{{with .Module}}{{if not .Main}}{{.Path}} {{.Version}} {{.Dir}}{{end}}{{end}}' "$1"
}
{ deps ./cmd/host; GOOS=js GOARCH=wasm deps ./cmd/wasm; } | LC_ALL=C sort -u >/tmp/modules
exec >/out/viewer/NOTICES.txt
echo 'Go runtime and wasm_exec.js'
cat /usr/share/licenses/go/LICENSE
shopt -s nullglob nocaseglob
while read -r module version dir; do
  printf '\n--- %s %s ---\n' "$module" "$version"
  licenses=("$dir"/LICENSE* "$dir"/COPYING*)
  ((${#licenses[@]})) || { echo "Missing license for $module" >&2; exit 1; }
  for file in "${licenses[@]}" "$dir"/NOTICE* "$dir"/PATENTS; do
    if [[ -f $file ]]; then cat "$file"; fi
  done
done </tmp/modules
