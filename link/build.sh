#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
out=${1:-dist}
mkdir -p "$out/viewer"
source ./build-tags.sh
go build -trimpath -tags "$tags" -o "$out/host" ./cmd/host
GOOS=js GOARCH=wasm go build -trimpath -tags "$tags" -ldflags="-s -w" -o "$out/viewer/tailcat.wasm" ./cmd/wasm
cp "$(go env GOROOT)/lib/wasm/wasm_exec.js" ../viewer/* "$out/viewer/"
