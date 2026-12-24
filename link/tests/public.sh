#!/bin/bash
# Opt-in smoke test with public Tailcat infrastructure. No published ports.
set -euo pipefail
cd "$(dirname "$0")/../.."
docker run --rm --pull=never --cap-drop ALL --security-opt no-new-privileges \
  --shm-size=512m --add-host phenome.github.io:127.0.0.1 \
  -v "$PWD:/src:ro" -w /src/link phenome-tailremote-web:local bash -euo pipefail -c '
  bin=$(mktemp -d)
  ./build.sh "$bin"
  PIN=$(cd "$bin" && openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 \
    -nodes -days 1 -subj /CN=phenome.github.io -addext "subjectAltName=DNS:phenome.github.io" \
    -keyout key.pem -out cert.pem && openssl x509 -in cert.pem -pubkey -noout | \
    openssl pkey -pubin -outform der | openssl dgst -sha256 -binary | openssl base64)
  export PIN
  timeout 65 node tests/public.cjs "$bin"
'
