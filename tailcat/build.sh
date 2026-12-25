#!/bin/bash
# Builds the bridge, and the static viewer to publish, into the given directory.
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p "$1/viewer"
go mod download github.com/tailscale/tailcat
tags=$(cat "$(go list -m -f '{{.Dir}}' github.com/tailscale/tailcat)/build-tags.txt"),ts_omit_ssh
go build -trimpath -tags "$tags" -ldflags="-s -w" -o "$1/tailremote-tailcat" .
GOOS=js GOARCH=wasm go build -trimpath -tags "$tags" -ldflags="-s -w" -o "$1/viewer/tailcat.wasm" ./wasm
cp "$(go env GOROOT)/lib/wasm/wasm_exec.js" page/* ../web/icon.svg ../web/icon-180.png "$1/viewer/"
