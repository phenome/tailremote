#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
out=${1:-dist}
mkdir -p "$out/viewer"
source ./build-tags.sh
go build -trimpath -tags "$tags" -o "$out/tailremote" ./cmd/host
go build -trimpath -tags "$tags" -ldflags="-X main.preview=true" -o "$out/host" ./cmd/host
GOOS=js GOARCH=wasm go build -trimpath -tags "$tags" -ldflags="-s -w" -o "$out/viewer/tailcat.wasm" ./cmd/wasm
cp "$(go env GOROOT)/lib/wasm/wasm_exec.js" ../viewer/* "$out/viewer/"
# Keep the ordinary host's inline status prefetch and absolute URLs off Pages.
# Only mount the original viewer body after a v2 host has verified its session.
mkdir -p "$out/viewer/web"
cp ../web/*.js ../web/style.css ../web/icon.svg "$out/viewer/web/"
cp -r ../web/i18n "$out/viewer/web/"
{
  echo '<template id="tailcatViewer">'
  sed -n '/<body /,/<\/body>/ { /<body /d; /<\/body>/d; s|src="/|src="./web/|g; p; }' ../web/index.html
  echo '</template>'
} >"$out/viewer/body.tmp"
sed -i "/^<body>/r $out/viewer/body.tmp" "$out/viewer/index.html"
rm "$out/viewer/body.tmp"
