#!/usr/bin/env bash
# Only inside a disposable Linux mount + network namespace. No external DB or environment.
set -euo pipefail
if [[ ( $# != 3 && $# != 4 && $# != 6 ) || $(id -u) != 0 || $(readlink /proc/self/ns/mnt) == $(readlink /proc/1/ns/mnt) || $(readlink /proc/self/ns/net) == $(readlink /proc/1/ns/net) ]]; then
  echo 'Requires private mount and network namespaces: PG14 archive, identity-only server, default server, optional accounts test ELF.' >&2
  exit 2
fi
if [[ $# == 6 ]]; then
  account_app=$(realpath "$5")
  modules_app=$(realpath "$6")
fi
archive=$(realpath "$1")
identity=$(realpath "$2")
market=$(realpath "$3")
if [[ $# -ge 4 ]]; then accounts=$(realpath "$4"); fi
root=$(realpath "$(dirname "$0")/../..")
mount --make-rprivate /
mount -t tmpfs -o size=256m,mode=755 tmpfs /run
ip link set lo up
cd /run
mkdir pg
tar -xJf "$archive" -C pg --no-same-owner
if [[ $# == 6 ]]; then
  install -m 0755 "$account_app" accounts-server
  install -m 0755 "$modules_app" modules-server
fi
install -m 0755 "$identity" identity-server
install -m 0755 "$market" market-server
if [[ $# -ge 4 ]]; then install -m 0755 "$accounts" fixture-test; fi
install -d -m 0700 -o nobody data jkc-identity
run=(setpriv --reuid=nobody --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin HOME=/run/data)
pg=("${run[@]}" LD_LIBRARY_PATH=/run/pg/lib)
"${pg[@]}" pg/bin/initdb -D data --no-locale -E UTF8 -U fixture_owner -A peer --auth-host=reject --no-sync >/dev/null
printf "local jkc_identity jkc_identity peer map=fixture\nlocal jkc_market jkc_market peer map=fixture\nlocal all all reject\n" >data/pg_hba.conf
printf "fixture nobody jkc_identity\nfixture nobody jkc_market\n" >data/pg_ident.conf
sql() {
  "${pg[@]}" pg/bin/postgres --single -D data "$1" >/dev/null 2>fixture-errors
  if grep -Eq 'ERROR:|FATAL:' fixture-errors; then echo "Schema error in $1" >&2; exit 1; fi
}
printf '%s\n' 'CREATE ROLE jkc_identity LOGIN;' 'CREATE ROLE jkc_market LOGIN;' 'CREATE DATABASE jkc_identity;' 'CREATE DATABASE jkc_market;' | sql postgres
{
  sed 's/--.*//' "$root/identity/migrations/0001_identity.sql" "$root/identity/migrations/0003_sync_mail.sql" | tr '\n' ' '
  echo
  echo 'REVOKE CREATE ON SCHEMA public FROM PUBLIC;'
  echo 'GRANT USAGE ON SCHEMA jkc_identity TO jkc_identity;'
  echo 'GRANT SELECT(id,email,nickname,role,avatar_id,state,password_hash),UPDATE(password_hash,last_login) ON jkc_identity.accounts TO jkc_identity;'
  echo 'GRANT SELECT(digest,account_id,expires_at),INSERT(digest,account_id,expires_at),DELETE ON jkc_identity.sessions TO jkc_identity; GRANT SELECT(account_id,fund_code,added_at),INSERT(account_id,fund_code),DELETE ON jkc_identity.watchlist TO jkc_identity;'
  echo 'GRANT SELECT(account_id,prefs),INSERT(account_id,prefs),UPDATE(prefs) ON jkc_identity.settings TO jkc_identity;'
} | sql jkc_identity
{
  sed 's/--.*//' "$root/market/schema.sql" | tr '\n' ' '
  echo
  echo 'REVOKE CREATE ON SCHEMA public FROM PUBLIC;'
  echo 'GRANT SELECT ON fund_snapshot,fund_info,fund_daily,fund_fee,fund_holdings,fund_category,asset_master,asset_daily,fund_asset_map,trade_calendar,fund_est_verified TO jkc_market;'
} | sql jkc_market
id_url='postgresql://jkc_identity@localhost:55439/jkc_identity?host=/run/jkc-identity'
market_url='postgresql://jkc_market@localhost:55439/jkc_market?host=/run/jkc-identity'
ctl() { "${pg[@]}" pg/bin/pg_ctl -D data -w "$@" >/dev/null; }
stop() {
  if [[ -n ${pid:-} ]]; then kill -TERM "$pid" 2>/dev/null || true; wait "$pid" || true; unset pid; fi
}
cleanup() { stop; if [[ -f data/postmaster.pid ]]; then ctl -m fast stop; fi; }
trap cleanup EXIT
start_db() { ctl -l data/local.log -o "-h '' -k /run/jkc-identity -p 55439" start; }
start() {
  "${run[@]}" JKC_BIND=127.0.0.1:0 JKC_SERVICE_MODE="$1" DATABASE_URL="$2" "./$1-server" 2>status &
  pid=$!
  for i in {1..50}; do if grep -q 'listening on' status; then break; fi; sleep 0.1; done
  port=$(sed -n 's/^jkc-server listening on 127\.0\.0\.1:\([0-9]*\)$/\1/p' status)
  [[ $port =~ ^[0-9]+$ ]]
}
probe() {
  actual=$(curl --noproxy '*' -sS --max-time 6 -X "${3:-GET}" -o result -w '%{http_code}' "http://127.0.0.1:$port/$1")
  if [[ $actual != "$2" ]]; then echo "$1 expected $2 received $actual" >&2; exit 1; fi
}
start_db
start identity "$id_url"
probe healthz 200
probe readyz 503
probe api/v1/health 200
grep -q '"status":"degraded"' result
stop
start market "$market_url"
probe readyz 503
stop
ctl -m fast stop
echo "INSERT INTO jkc_identity.accounts(id,email,state,password_hash) VALUES(gen_random_uuid(),'fixture@example.invalid','active','disabled');" | sql jkc_identity
printf '%s\n' "INSERT INTO fund_info(code,name,market) VALUES('599991','fixture','SH');" "INSERT INTO fund_daily(code,trade_date,close,nav,premium_rate) VALUES('599991',current_date-1,1.0012,1.0,0.1234);" 'REFRESH MATERIALIZED VIEW fund_snapshot;' | sql jkc_market
start_db
start identity "$id_url"
probe readyz 200
probe api/v1/health 200
grep -q '"service":"identity"' result
probe api/v1/auth/me 401
probe api/v1/funds 404
probe api/v1/admin/users 404
probe api/v1/auth/register 404 POST
probe api/v1/alerts 404
stop
start market "$market_url"
probe readyz 200
probe api/v1/funds 200
grep -q '599991' result
probe api/v1/funds/599991 200
grep -q '"profit_premium_rate":0[.]1234' result
probe api/v1/funds/599991/chart 200
probe api/v1/funds/599991/est_nav 200
grep -q '"data":null' result
probe api/v1/auth/me 404
probe api/v1/watchlist 404
curl -q --noproxy '*' -fsS --max-time 6 -H 'Content-Type: application/json' --data '{"codes":["599991"],"page":1,"size":50,"sort":"premium_rate","order":"desc","show_suspended":false,"show_unpurchasable":false,"show_missing_premium":false}' "http://127.0.0.1:$port/api/v1/funds/query" -o result
grep -q '"code":0' result
grep -q '599991' result
probe api/v1/admin/monitor 404
stop
ctl -m fast stop
echo 'REVOKE SELECT ON fund_est_verified FROM jkc_market; DROP VIEW fund_est_verified;' | sql jkc_market
start_db
start market "$market_url"
probe readyz 200
probe api/v1/funds 200
probe api/v1/funds/599991/chart 200
probe api/v1/funds/599991/est_nav 200
grep -q '"data":null' result
stop
ctl -m fast stop
echo 'GRANT SELECT ON fund_est_nav TO jkc_market;' | sql jkc_market
start_db
start market "$market_url"
probe readyz 503
stop
ctl -m fast stop
echo 'REVOKE SELECT ON fund_est_nav FROM jkc_market;' | sql jkc_market
echo 'REVOKE UPDATE(last_login) ON jkc_identity.accounts FROM jkc_identity;' | sql jkc_identity
echo 'GRANT INSERT ON fund_daily TO jkc_market;' | sql jkc_market
start_db
start identity "$id_url"
probe readyz 503
stop
start market "$market_url"
probe readyz 503
stop
if [[ $# -ge 4 ]]; then
  ctl -m fast stop
  printf '%s\n' 'CREATE ROLE jkc_accounts LOGIN;' 'CREATE ROLE jkc_seed LOGIN;' 'CREATE ROLE jkc_modules LOGIN NOINHERIT;' | sql postgres
  {
    sed 's/--.*//' "$root/identity/migrations/0002_management.sql" "$root/server/tools/accounts-grants.sql" "$root/formula/schema.sql" "$root/operations/schema.sql" "$root/server/tools/modules-grants.sql" | tr '\n' ' '
    echo
    echo 'GRANT USAGE ON SCHEMA jkc_identity TO jkc_seed; GRANT INSERT(id,email,state,password_hash,role) ON jkc_identity.accounts TO jkc_seed;'
    echo "INSERT INTO jkc_ops.fund_projection(code,trade_date,close,nav,premium_rate,nav_date,nav_type) VALUES('599991',(now() AT TIME ZONE 'Asia/Shanghai')::date,1.1,1,10,(now() AT TIME ZONE 'Asia/Shanghai')::date,'confirmed');"
  } | sql jkc_identity
  printf 'local jkc_identity jkc_accounts,jkc_modules,jkc_seed peer map=fixture\nlocal all all reject\n' >data/pg_hba.conf
  printf 'fixture nobody jkc_accounts\nfixture nobody jkc_modules\nfixture nobody jkc_seed\n' >data/pg_ident.conf
  printf "cluster_name='jkc_test_accounts'\n" >>data/postgresql.conf
  start_db
  if [[ $# == 6 ]]; then
    start accounts 'postgresql://jkc_accounts@localhost:55439/jkc_identity?host=/run/jkc-identity'
    probe readyz 200
    probe api/v1/auth/capabilities 200
    grep -q '"mode":"accounts"' result
    grep -q '"registration":false' result
    probe api/v1/auth/register 403 POST
    probe api/v1/auth/recover 503 POST
    probe api/v1/admin/users 404
    probe api/v1/formulas 404
    stop
    module_url='postgresql://jkc_modules@localhost:55439/jkc_identity?host=/run/jkc-identity'
    start modules "$module_url"
    probe readyz 200
    probe api/v1/health 200
    grep -q '"service":"modules"' result
    probe api/v1/alerts 401
    probe api/v1/formulas 401
    probe api/v1/admin/users 401
    probe api/v1/diagnostics 401
    probe api/v1/funds 404
    probe api/v1/auth/me 404
    stop
  fi
  "${run[@]}" JKC_HOST_mnt="$(readlink /proc/1/ns/mnt)" JKC_HOST_net="$(readlink /proc/1/ns/net)" JKC_TEST_NAMESPACE=isolated-fixture ./fixture-test --ignored --exact personal_account
  if [[ $# == 6 ]]; then
    ctl -m fast stop
    echo 'GRANT UPDATE(nav) ON jkc_ops.fund_projection TO jkc_modules;' | sql jkc_identity
    start_db
    start modules "$module_url"
    probe readyz 503
    stop
    ctl -m fast stop
    echo 'REVOKE UPDATE(nav) ON jkc_ops.fund_projection FROM jkc_modules; GRANT SELECT(password_hash) ON jkc_identity.accounts TO jkc_modules;' | sql jkc_identity
    start_db
    start modules "$module_url"
    probe readyz 503
    stop
  fi
fi
echo 'PG14 isolation passed: empty, active, missing permission, excess permission, cross-domain routes'
