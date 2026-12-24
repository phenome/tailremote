#!/bin/bash
# Run inside the release container on the final distribution.
set -euo pipefail
cd /out
name=tailremote-v0.1.0-tailcat.1-arch-x86_64
sha256sum -c SHA256SUMS
tar xzf "$name.tar.gz" -C /tmp
cd "/tmp/$name"
test -x host && test -x tailremote-capture || exit 1
grep -F "https://github.com/phenome/tailremote/tree/$1" README.md
cmp LICENSE /out/viewer/LICENSE.txt
cmp NOTICES.txt /out/viewer/NOTICES.txt
grep -F 'github.com/tailscale/tailcat v0.8.0' NOTICES.txt
cd /out/viewer
grep -F "https://github.com/phenome/tailremote/tree/$1" index.html
diff -u <(printf '%s\n' .nojekyll LICENSE.txt NOTICES.txt desktop.js direct.js index.html pair.js style.css tailcat.wasm wasm_exec.js) \
  <(find . -mindepth 1 -printf '%P\n' | LC_ALL=C sort)
