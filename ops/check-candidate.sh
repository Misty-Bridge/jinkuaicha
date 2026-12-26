#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C
fail() { printf '%s\n' "$1" >&2; exit 1; }
case "${1:-}" in
  preflight)
    [[ $# == 3 && $3 =~ ^[a-fA-F0-9]{64}$ ]] || fail 'Expected binary and trusted SHA-256'
    [[ -f $2 && ! -L $2 && -x $2 ]] || fail 'Missing executable'
    digest=$(sha256sum < "$2")
    [[ ${digest%% *} == ${3,,} ]] || fail 'Digest mismatch'
    [[ $(uname -m) == x86_64 ]] || fail 'Wrong host architecture'
    readelf -h -- "$2" | grep -E 'Machine:.*X86-64' >/dev/null || fail 'Wrong ELF architecture'
    versions=$(readelf -V -- "$2")
    required=$(printf '%s\n' "$versions" | grep -oE 'GLIBC_[0-9.]+' | cut -d_ -f2 | sort -V | tail -1)
    [[ -n $required ]] && dpkg --compare-versions "$(getconf GNU_LIBC_VERSION | cut -d' ' -f2)" ge "$required" || fail 'Incompatible glibc'
    [[ -S /run/jkc-identity/.s.PGSQL.55439 ]] || fail 'Missing isolated database socket'
    listeners=$(ss -H -ltn 'sport = :18081')
    [[ -z $listeners ]] || fail 'Candidate port in use'
    awk '/^MemAvailable:/{ok=($2>=524288)} END{exit !ok}' /proc/meminfo || fail 'Less than 512 MiB available'
    df -Pm /opt | awk 'NR==2{ok=($4>=4096)} END{exit !ok}' || fail 'Less than 4 GiB free'
    ;;
  smoke)
    listeners=$(ss -H -ltn 'sport = :18081' | awk '{print $4}')
    [[ $listeners == 127.0.0.1:18081 ]] || fail 'Unexpected listener'
    for endpoint in healthz readyz api/v1/health; do
      curl -q --noproxy '*' --fail --silent --max-time 5 "http://127.0.0.1:18081/$endpoint" |
        python3 -c 'import json,sys
d=json.load(sys.stdin)
ok=(d.get("code")==0 and d["data"]["database"]=="ok" and d["data"]["status"]=="ok") if sys.argv[1]=="api/v1/health" else d.get("status")=="ok"
sys.exit(0 if ok else 1)' "$endpoint" 2>/dev/null || fail "Failed $endpoint"
    done
    ;;
  *) fail 'Usage: bash check-candidate.sh preflight BINARY SHA256 | smoke' ;;
esac
printf '%s\n' 'OK'
