#!/usr/bin/env bash
# Only the synthetic acceptance instance. Full readiness requires its temporary fixture.
set -euo pipefail
export LC_ALL=C
[[ $# == 1 && ( $1 == live || $1 == ready ) ]] || exit 2
cd /opt/jkc-rc4/current
[[ $(ss -H -ltn 'sport = :18084' | awk '{print $4}') == 127.0.0.1:18084 ]]
[[ -S /run/jkc-rc4/.s.PGSQL.55439 ]]
[[ $(systemctl is-active jkc-rc4.service) == active ]]
pid=$(systemctl show -p MainPID --value jkc-rc4.service)
[[ $pid =~ ^[1-9][0-9]*$ ]]
[[ $(stat -Lc '%d:%i' /proc/"$pid"/root/run/jkc-identity/.s.PGSQL.55439) == "$(stat -Lc '%d:%i' /run/jkc-rc4/.s.PGSQL.55439)" ]]
paths=(healthz)
if [[ $1 == ready ]]; then paths+=(readyz api/v1/health); fi
for endpoint in "${paths[@]}"; do
  curl -q --noproxy '*' --fail --silent --max-time 5 --write-out '\n%{http_code}\n%{content_type}' "http://127.0.0.1:18084/$endpoint" |
    ./jkc-smoke "$endpoint"
done
printf 'rc4 %s OK\n' "$1"
