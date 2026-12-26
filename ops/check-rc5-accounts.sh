#!/usr/bin/env bash
# Synthetic accounts service. Refuse the wrong mount or a non-loopback listener.
set -euo pipefail
export LC_ALL=C
[[ $# == 1 && ( $1 == live || $1 == ready ) ]] || exit 2
cd /opt/jkc-rc5/accounts
[[ $(ss -H -ltn 'sport = :18086' | awk '{print $4}') == 127.0.0.1:18086 ]]
[[ $(systemctl is-active jkc-rc5-accounts.service) == active ]]
pid=$(systemctl show -p MainPID --value jkc-rc5-accounts.service)
[[ $pid =~ ^[1-9][0-9]*$ ]]
[[ -S /run/jkc-rc4/.s.PGSQL.55439 ]]
[[ $(stat -Lc '%d:%i' /proc/"$pid"/root/run/jkc-identity/.s.PGSQL.55439) == "$(stat -Lc '%d:%i' /run/jkc-rc4/.s.PGSQL.55439)" ]]
paths=(healthz)
if [[ $1 == ready ]]; then paths+=(readyz api/v1/health); fi
for endpoint in "${paths[@]}"; do
  curl -q --noproxy '*' --fail --silent --max-time 5 --write-out '\n%{http_code}\n%{content_type}' "http://127.0.0.1:18086/$endpoint" |
    ./jkc-smoke "$endpoint"
done
printf 'accounts %s OK\n' "$1"
