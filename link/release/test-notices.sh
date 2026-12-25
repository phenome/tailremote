#!/bin/bash
# Run in a disposable release container with a candidate mounted at /candidate.
# Both notice files agree and the re-packed archive has a fresh checksum.
set -euo pipefail
cd /out
source /check/version.sh
cp -r /candidate/{viewer,RELEASE.md} .
tar xzf "/candidate/$name.tar.gz"
notice=${2:-Opus}
case "$notice" in
  Opus) sed -i '/^Copyright 2001-2011 Xiph.Org,/d' "$name/NOTICES.txt" ;;
  wlr-data-control-unstable-v1.xml) sed -i '/^    Copyright © 2018 Simon Ser$/d' "$name/NOTICES.txt" ;;
  *) exit 1 ;;
esac
cp "$name/NOTICES.txt" viewer/
tar czf "$name.tar.gz" "$name"
sha256sum "$name.tar.gz" >SHA256SUMS
if bash /check/check.sh "$1" /README.md /web /THIRD_PARTY_LICENSES.md /protocols >/tmp/result 2>&1; then
  echo "Accepted matching notices without the $notice copyright" >&2
  exit 1
fi
grep -Fq "Missing or altered $notice notice" /tmp/result || { cat /tmp/result; exit 1; }
echo "PASS matching notices missing the $notice copyright were rejected"
