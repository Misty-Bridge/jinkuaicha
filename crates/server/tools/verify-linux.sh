#!/usr/bin/env bash
set -euo pipefail
cd "${1:?supply a release directory}"
case "${2:-both}" in
  both) bins=(jkc-server jkc-transfer) ;;
  identity) bins=(jkc-server jkc-smoke) ;;
  market|accounts|modules) bins=(jkc-server) ;;
  shadow) bins=(public_shadow) ;;
  transfer) bins=(jkc-transfer) ;;
  *) exit 2 ;;
esac
for bin in "${bins[@]}"; do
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
if [[ ${2:-both} == shadow ]]; then
  if printf '%s' '<html>unexpected</html>' | env -i ./public_shadow --stdin >/dev/null 2>&1; then exit 1; fi
  exit 0
fi
if [[ ${2:-both} == transfer ]]; then
  env -i ./jkc-transfer protection-check
  exit
fi
if [[ ${2:-both} == identity ]]; then
  printf '%s\n200\napplication/json' '{"status":"ok"}' | ./jkc-smoke readyz
  if printf '%s\n200\napplication/json' '{"code":0,"data":{"status":"degraded","database":"error"}}' | ./jkc-smoke api/v1/health; then exit 1; fi
fi
# Launch only freshly built, trusted artifacts in a clean environment.
tmp=$(mktemp)
pid=
cleanup() {
  if [[ -n $pid ]]; then kill -TERM "$pid" 2>/dev/null || true; wait "$pid" || true; fi
  rm -f -- "$tmp"
}
trap cleanup EXIT
mode=()
case "${2:-both}" in
  market|identity|accounts|modules) mode=("JKC_SERVICE_MODE=$2") ;;
esac
env -i "${mode[@]}" JKC_BIND=127.0.0.1:0 JKC_ALLOWED_ORIGINS=https://app.example.org ./jkc-server 2>"$tmp" &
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
