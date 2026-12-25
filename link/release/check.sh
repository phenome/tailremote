#!/bin/bash
# Run inside the release container on the final distribution.
set -euo pipefail
cd /out
source "$(dirname "$0")/version.sh"
sha256sum -c SHA256SUMS
tar xzf "$name.tar.gz" -C /tmp
cd "/tmp/$name"
test -x tailremote && test -x tailremote-host && test -x host && test -x tailremote-capture || exit 1
cmp README.md /out/RELEASE.md
grep -Fq "# TailRemote $version ·" README.md
readme=${2:-/out/src/README.md}
grep -Fq "[Download $version](https://github.com/phenome/tailremote/releases/tag/$version)" "$readme"
for doc in README.md "$readme"; do
  grep -Fxq "  tar xzf $name.tar.gz &&" "$doc"
  grep -Fxq "  cd $name" "$doc"
done
grep -F "https://github.com/phenome/tailremote/tree/$1" README.md
cmp LICENSE /out/viewer/LICENSE.txt
cmp NOTICES.txt /out/viewer/NOTICES.txt
grep -F 'github.com/tailscale/tailcat v0.8.0' NOTICES.txt
cd /out/viewer
test -s web/app.js && test -s web/panels.js && test -s web/style.css || exit 1
grep -Fq '<template id="tailcatViewer">' index.html
grep -F "https://github.com/phenome/tailremote/tree/$1" index.html
diff -u <(printf '%s\n' .nojekyll LICENSE.txt NOTICES.txt desktop.js direct.js index.html pair.js style.css tailcat.wasm wasm_exec.js web) \
  <(find . -maxdepth 1 -mindepth 1 -printf '%P\n' | LC_ALL=C sort)
