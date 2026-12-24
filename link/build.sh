#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
out=${1:-dist}
mkdir -p "$out/viewer"
go mod download github.com/tailscale/tailcat
tags=$(cat "$(go list -m -f '{{.Dir}}' github.com/tailscale/tailcat)/build-tags.txt"),ts_omit_ssh
go build -trimpath -tags "$tags" -o "$out/host" ./cmd/host
GOOS=js GOARCH=wasm go build -trimpath -tags "$tags" -ldflags="-s -w" -o "$out/viewer/tailcat.wasm" ./cmd/wasm
cp "$(go env GOROOT)/lib/wasm/wasm_exec.js" ../viewer/* "$out/viewer/"
