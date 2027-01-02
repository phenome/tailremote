#!/bin/bash
# Makes the certificate that signs this fork's Mac app, see docs/DEVELOPMENT.md. Needs OpenSSL 3, or the one of macOS.
set -euo pipefail
umask 077
out=${1:?Usage: make-certificate.sh <new folder> [name]}
name=${2:-TailRemote fork (phenome)}
mkdir "$out"
trap 'rm -rf "$out"' EXIT # until all of it is there
openssl rand -hex 32 > "$out/password.txt"
cat > "$out/openssl.cnf" <<CNF
[req]
distinguished_name = dn
x509_extensions = ext
prompt = no
[dn]
CN = $name
[ext]
basicConstraints = critical, CA:FALSE
keyUsage = critical, digitalSignature
extendedKeyUsage = critical, codeSigning
subjectKeyIdentifier = hash
CNF
# The key goes through the pipe, so it is never on the disk without a password (-keyout - makes a file with LibreSSL).
# Older versions of macOS read only this p12 encryption. It is weak, but the password is long and random.
openssl req -x509 -newkey rsa:3072 -nodes -sha256 -days 7300 -config "$out/openssl.cnf" -keyout /dev/stdout \
    | openssl pkcs12 -export -name "$name" -passout "file:$out/password.txt" \
        -keypbe PBE-SHA1-3DES -certpbe PBE-SHA1-3DES -macalg sha1 -out "$out/certificate.p12"
openssl base64 -A -in "$out/certificate.p12" -out "$out/certificate.p12.base64"
rm "$out/openssl.cnf"
openssl pkcs12 -in "$out/certificate.p12" -passin "file:$out/password.txt" -nokeys \
    | openssl x509 -noout -subject -enddate -fingerprint -sha1 | sed '/Fingerprint/s/://g'
trap - EXIT
