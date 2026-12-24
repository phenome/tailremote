#!/bin/bash
set -euo pipefail
name=tailremote-v0.1.0-tailcat.1-arch-x86_64
cmake -S src/linux -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DTR_BUILD_CAPTURE=ON -DTR_CAPTURE_TEST_SWAY=OFF
cmake --build build --target tailremote-capture -j6
mkdir "$name"
mv host build/tailremote-capture "$name/"
cp src/LICENSE "$name/"
# Include copyright notices from the Wayland protocol definitions.
for xml in src/linux/protocols/*.xml /usr/share/wayland-protocols/{unstable/{linux-dmabuf,idle-inhibit,xdg-output,xdg-decoration},stable/xdg-shell,staging/fractional-scale,stable/viewporter}/*.xml; do
  printf '\n--- %s ---\n' "${xml##*/}"
  sed -n '/<copyright>/,/<\/copyright>/p' "$xml"
done >>viewer/NOTICES.txt
cp viewer/NOTICES.txt "$name/"
sed "s/@COMMIT@/$1/g" src/link/release/RELEASE.md >RELEASE.md
cp RELEASE.md "$name/README.md"
tar --sort=name --mtime="@$2" --owner=0 --group=0 --numeric-owner \
  -cf - "$name" | gzip -n >"$name.tar.gz"
sha256sum "$name.tar.gz" >SHA256SUMS
