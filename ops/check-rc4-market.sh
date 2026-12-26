#!/usr/bin/env bash
# Synthetic market only. Do not use the identity listener or a default database.
set -euo pipefail
export LC_ALL=C
[[ $# == 1 && ( $1 == live || $1 == ready ) ]] || exit 2
cd /opt/jkc-rc4/market
[[ $(ss -H -ltn 'sport = :18085' | awk '{print $4}') == 127.0.0.1:18085 ]]
[[ $(systemctl is-active jkc-rc4-market.service) == active ]]
pid=$(systemctl show -p MainPID --value jkc-rc4-market.service)
[[ $pid =~ ^[1-9][0-9]*$ ]]
[[ -S /run/jkc-rc4/.s.PGSQL.55439 ]]
[[ $(stat -Lc '%d:%i' /proc/"$pid"/root/run/jkc-rc4/.s.PGSQL.55439) == "$(stat -Lc '%d:%i' /run/jkc-rc4/.s.PGSQL.55439)" ]]
paths=(healthz)
if [[ $1 == ready ]]; then paths+=(readyz api/v1/health); fi
for endpoint in "${paths[@]}"; do
  curl -q --noproxy '*' --fail --silent --max-time 5 --write-out '\n%{http_code}\n%{content_type}' "http://127.0.0.1:18085/$endpoint" |
    ./jkc-smoke "$endpoint"
done
printf 'market %s OK\n' "$1"
