#!/bin/bash
# Run inside the release container on the final distribution.
set -euo pipefail
cd /out
source "$(dirname "$0")/version.sh"
sha256sum -c SHA256SUMS
# Require the two production pairs and their documentation in one directory.
tar tzf "$name.tar.gz" | LC_ALL=C sort > /tmp/archive-list
printf '%s\n' "$name"/{,LICENSE,NOTICES.txt,README.md,host,tailremote,tailremote-capture,tailremote-host} |
  diff -u - /tmp/archive-list
tar xzf "$name.tar.gz" -C /tmp
cd "/tmp/$name"
test -x tailremote && test -x tailremote-host && test -x host && test -x tailremote-capture || exit 1
# Both callers disable networking. A valid no-argument launch reaches
# relay discovery, while the previous preview rejects the missing pin.
mkdir /tmp/bin
ln -s "$PWD/tailremote" /tmp/bin/tailremote
output=$(PATH="/tmp/bin:$PATH" timeout 10 script -qec 'exec tailremote' /dev/null </dev/null) && exit 1
[[ $output == *"Cannot reach relay. Sharing stopped."* ]] ||
  { echo 'Packaged tailremote failed the offline PATH launch' >&2; exit 1; }
./tailremote --help > /tmp/launcher-help 2>&1
grep -Fq "tailremote-host --help" /tmp/launcher-help
output=$(timeout 10 script -qec "exec ./host" /dev/null </dev/null) && exit 1
[[ $output == *"The preview requires --display OUTPUT."* ]] || exit 1
./tailremote-host --help > /tmp/native-help
grep -Fq 'tailremote-host up' /tmp/native-help
cmp README.md /out/RELEASE.md
grep -Fq "# TailRemote $version ·" README.md
readme=${2:-/out/src/README.md}
grep -Fq "[Download $version](https://github.com/phenome/tailremote/releases/tag/$version)" "$readme"
for doc in README.md "$readme"; do
  for flag in --display --control --audio --clipboard --files --full-access --offer; do
    grep -Fq -- "$flag" /tmp/launcher-help
    grep -Fq -- "$flag" "$doc" || { echo "Missing $flag in $doc" >&2; exit 1; }
  done
  grep -Fxq "  ./tailremote" "$doc" || { echo "Missing ./tailremote quick start in $doc" >&2; exit 1; }
  grep -Fxq "  tar xzf $name.tar.gz &&" "$doc"
  grep -Fxq "  cd $name &&" "$doc"
done
grep -F "https://github.com/phenome/tailremote/tree/$1" README.md
cmp LICENSE /out/viewer/LICENSE.txt
cmp NOTICES.txt /out/viewer/NOTICES.txt
grep -F 'github.com/tailscale/tailcat v0.8.0' NOTICES.txt
# Compare both distributions to the source, even when their notices agree.
python - "${4:-/out/src/THIRD_PARTY_LICENSES.md}" "${5:-/out/src/linux/protocols}" NOTICES.txt /out/viewer/NOTICES.txt <<'PYTHON'
from pathlib import Path
import sys

source = Path(sys.argv[1]).read_bytes()
heading = b'### Opus / RFC 6716 BSD-3-Clause License Notice\n'
start = source.index(heading)
end = source.index(b'\n```\n', start) + len(b'\n```\n')
notice = source[start:end]
notices = {'Opus': notice}
protocols = Path(sys.argv[2])
if not (protocols / 'wlr-data-control-unstable-v1.xml').is_file():
    sys.exit('Missing clipboard protocol source')
for path in sorted(protocols.glob('*.xml')):
    data = path.read_bytes()
    if b'<copyright>' in data:
        start = data.index(b'<copyright>')
        end = data.index(b'</copyright>', start) + len(b'</copyright>')
        notices[path.name] = data[start:end]
for path in sys.argv[3:]:
    delivered = Path(path).read_bytes()
    for name, expected in notices.items():
        if expected not in delivered:
            sys.exit(f'Missing or altered {name} notice in {path}')
PYTHON
cd /out/viewer
for asset in web/{app.js,panels.js,style.css,private-{aux,audio,bytes,clip,file}.js}; do
  test -s "$asset" || { echo "Missing viewer asset $asset" >&2; exit 1; }
done
# Compare the staged viewer with the same revision used for packaging.
web=${3:-/out/src/web}
for asset in "$web"/*.js "$web/style.css" "$web/icon.svg"; do
  cmp "$asset" "web/${asset##*/}"
done
diff -r "$web/i18n" web/i18n
grep -Fq '<template id="tailcatViewer">' index.html
grep -F "https://github.com/phenome/tailremote/tree/$1" index.html
diff -u <(printf '%s\n' .nojekyll LICENSE.txt NOTICES.txt desktop.js direct.js index.html pair.js style.css tailcat.wasm wasm_exec.js web) \
  <(find . -maxdepth 1 -mindepth 1 -printf '%P\n' | LC_ALL=C sort)
