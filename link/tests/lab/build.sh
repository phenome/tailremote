#!/bin/bash
set -euo pipefail
# Bring Node and its dynamic dependencies into the desktop container.
cp /usr/bin/node /work/
cp -r /opt/web/node_modules /work/
mkdir /work/lib
ldd /usr/bin/node | awk '$2 == "=>" { print $3 }' | xargs cp -L -t /work/lib
./build.sh /work/bin
tags=$(cat "$(go list -m -f '{{.Dir}}' github.com/tailscale/tailcat)/build-tags.txt"),ts_omit_ssh
go build -trimpath -tags "$tags" -o /work/bin/ ./tests/fixture ./tests/probe
