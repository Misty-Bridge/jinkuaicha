#!/usr/bin/env bash
set -euo pipefail
cd "${1:?supply a release directory}"
for bin in jkc-server jkc-transfer; do
  test -x "$bin"
  readelf -h "$bin" | grep -E 'Class:|Machine:'
  readelf -h "$bin" | grep -q 'X86-64'
  readelf -d "$bin" | grep NEEDED
  max=$(readelf --version-info "$bin" | grep -oE 'GLIBC_[0-9.]+' | cut -d_ -f2 | sort -V | tail -1)
  echo "$bin requires glibc $max"
  dpkg --compare-versions "$max" le 2.35
  if LC_ALL=C grep -aEq '([a-zA-Z]:[\\/]+Users[\\/]|/hom[e]/[^/]+/)' "$bin"; then
    echo 'Unexpected build path' >&2
    exit 1
  fi
  sha256sum "$bin"
done
# Launch only freshly built, trusted artifacts in a clean environment.
tmp=$(mktemp)
pid=
cleanup() {
  if [[ -n $pid ]]; then kill -TERM "$pid" 2>/dev/null || true; wait "$pid" || true; fi
  rm -f -- "$tmp"
}
trap cleanup EXIT
env -i JKC_BIND=127.0.0.1:0 JKC_ALLOWED_ORIGINS=https://app.example.org ./jkc-server 2>"$tmp" &
pid=$!
for attempt in {1..60}; do
  if grep -q 'listening on' "$tmp"; then break; fi
  sleep 0.1
done
port=$(sed -n 's/^jkc-server listening on 127\.0\.0\.1:\([0-9]*\)$/\1/p' "$tmp")
[[ $port =~ ^[0-9]+$ ]]
base="http://127.0.0.1:$port"
curl --noproxy '*' -fsS "$base/healthz" | grep -q '"status":"ok"'
[[ $(curl --noproxy '*' -sS -o /dev/null -w '%{http_code}' "$base/readyz") == 503 ]]
curl --noproxy '*' -fsS "$base/api/v1/health" | grep -q '"status":"degraded"'
curl --noproxy '*' -fsS -X OPTIONS -D - -o /dev/null -H 'Origin: https://app.example.org' -H 'Access-Control-Request-Method: PUT' -H 'Access-Control-Request-Headers: authorization,content-type' "$base/api/v1/settings" | grep -i 'access-control-allow-origin: https://app.example.org'
echo 'Linux local HTTP smoke passed'
