#!/usr/bin/env bash
set -euo pipefail
HOSTNAME="${1:-esp-relay.local}"
[[ "$HOSTNAME" == *.local ]] || HOSTNAME="${HOSTNAME}.local"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$ROOT/main/certs"
umask 077
openssl ecparam -name prime256v1 -genkey -noout -out "$ROOT/main/certs/server.key"
openssl req -new -x509 -key "$ROOT/main/certs/server.key" \
  -sha256 -days 3650 -out "$ROOT/main/certs/server.crt" \
  -subj "/CN=${HOSTNAME}" \
  -addext "subjectAltName=DNS:${HOSTNAME}" \
  -addext "keyUsage=digitalSignature,keyAgreement" \
  -addext "extendedKeyUsage=serverAuth"
chmod 600 "$ROOT/main/certs/server.key"
chmod 644 "$ROOT/main/certs/server.crt"
printf 'Created certificate for %s\n' "$HOSTNAME"
printf 'Certificate: %s/main/certs/server.crt\nPrivate key: %s/main/certs/server.key\n' "$ROOT" "$ROOT"
