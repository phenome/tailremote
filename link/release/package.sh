#!/bin/bash
set -euo pipefail
source "$(dirname "$0")/version.sh"
# Desktop sound is optional for developer builds but required in the package.
pkg-config --exists --print-errors libpipewire-0.3
cmake -S src/linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTR_BUILD_CAPTURE=ON -DTR_CAPTURE_TEST_SWAY=OFF
cmake --build build --target tailremote tailremote-capture -j6
mkdir "$name"
mv build/tailremote "$name/tailremote-host"
mv tailremote host build/tailremote-capture "$name/"
cp src/LICENSE "$name/"
# Include copyright notices from the Wayland protocol definitions.
for xml in src/linux/protocols/*.xml /usr/share/wayland-protocols/{unstable/{linux-dmabuf,idle-inhibit,xdg-output,xdg-decoration},stable/xdg-shell,staging/fractional-scale,stable/viewporter}/*.xml; do
  printf '\n--- %s ---\n' "${xml##*/}"
  sed -n '/<copyright>/,/<\/copyright>/p' "$xml"
done >>viewer/NOTICES.txt
printf '\n' >>viewer/NOTICES.txt
sed -n '/^### Opus \/ RFC 6716 /,/^```$/p' src/THIRD_PARTY_LICENSES.md >>viewer/NOTICES.txt
cp viewer/NOTICES.txt "$name/"
sed "s/@COMMIT@/$1/g; s/@VERSION@/$version/g; s/@NAME@/$name/g" src/link/release/RELEASE.md >RELEASE.md
cp RELEASE.md "$name/README.md"
tar --sort=name --mtime="@$2" --owner=0 --group=0 --numeric-owner \
  -cf - "$name" | gzip -n >"$name.tar.gz"
sha256sum "$name.tar.gz" >SHA256SUMS
