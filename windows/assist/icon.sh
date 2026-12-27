#!/bin/bash
# Makes Tail Assist's other icons from the drawing on its page, and the resources of its helper. Run it after changing one of them.
set -euo pipefail
cd "$(dirname "$0")"
page=../../tailcat/page/assist
png=$(mktemp -d)
trap 'rm -r "$png"' EXIT
echo '#small { display: inline !important } #large { display: none }' >"$png/small.css"
rsvg-convert -w 180 $page/icon.svg -o $page/icon-180.png
for size in 16 20 24; do rsvg-convert -w $size -s "$png/small.css" $page/icon.svg -o "$png/$size.png"; done
for size in 32 40 48 64 256; do rsvg-convert -w $size $page/icon.svg -o "$png/$size.png"; done
python3 - "$png"/{256,64,48,40,32,24,20,16}.png <<'EOF'
import sys
from PIL import Image
first, *others = map(Image.open, sys.argv[1:])
first.save("Assist.ico", append_images=others, sizes=[i.size for i in (first, *others)])
EOF
llvm-windres Helper.rc -O coff -o ../../tailcat/assist_windows_amd64.syso
