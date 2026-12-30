#!/bin/bash
# Builds the bridge, and the static viewer to publish, into the given directory.
# GOOS=windows builds the bridge for Windows.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p "$1/viewer"
go mod download github.com/tailscale/tailcat
tags=$(cat "$(go list -m -f '{{.Dir}}' github.com/tailscale/tailcat)/build-tags.txt"),ts_omit_ssh,ts_omit_dbus,nethttpomithttp2
page_tags=$tags,ts_omit_nattraversal,ts_omit_udptransport # browsers have no UDP
GOOS=$(go env GOHOSTOS) go test -tags "$tags" .
go build -trimpath -buildvcs=false -tags "$tags" -ldflags="-s -w" -o "$1/tailremote-tailcat$(go env GOEXE)" .
GOOS=js GOARCH=wasm go build -trimpath -buildvcs=false -tags "$page_tags" -ldflags="-s -w" -o "$1/viewer/tailcat.wasm" ./wasm
cp -r "$(go env GOROOT)/lib/wasm/wasm_exec.js" page/* ../web/i18n ../web/icon.svg ../web/icon-180.png ../LICENSE "$1/viewer/"
touch "$1/viewer/.nojekyll" # GitHub Pages publishes the files as they are

# The notices of everything in the two binaries. Go has the same licence text as
# its x/net module.
modules='{{with .Module}}{{if not .Main}}{{.Path}} {{.Dir}}{{end}}{{end}}'
{
  cat ../THIRD_PARTY_LICENSES.md
  { go list -deps -tags "$tags" -f "$modules" .; GOOS=js GOARCH=wasm go list -deps -tags "$page_tags" -f "$modules" ./wasm
    echo "Go $(go list -m -f '{{.Dir}}' golang.org/x/net)"; } | sort -u | while read -r name dir; do
    printf '\n### %s\n\n```text\n' "$name"
    find "$dir" -type f \( -name 'LICENSE*' -o -name 'BSD*' -o -name 'COPYING*' \) -exec cat {} + | grep '' # or stop without one
    printf '\n```\n'
  done
} >"$1/viewer/THIRD_PARTY_LICENSES.md"
