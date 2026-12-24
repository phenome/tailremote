#!/bin/bash
# Run inside an offline disposable container from link/.
set -euo pipefail
bin=$(realpath "$1")
bash tests/host.sh "$bin/host"
export SSL_CERT_FILE="$bin/cert.pem"
PIN=$(cd "$bin" && openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 \
  -nodes -days 1 -subj /CN=tailcat.dev \
  -addext "subjectAltName=DNS:tailcat.dev,DNS:derp1.ipn.dev,DNS:phenome.github.io" \
  -keyout key.pem -out cert.pem && openssl x509 -in cert.pem -pubkey -noout | \
  openssl pkey -pubin -outform der | openssl dgst -sha256 -binary | openssl base64)
export PIN
(cd "$bin" && exec ./fixture) &
pid=$!
trap 'kill "$pid"' EXIT
curl -fsS --retry 3 --retry-connrefused --cacert "$SSL_CERT_FILE" https://tailcat.dev/derpmap.json >/dev/null
node tests/viewer.cjs "$bin"
test ! -s "$bin/stdout" && test ! -s "$bin/stderr"
