#!/usr/bin/env bash
# Synthetic legacy snapshot -> cold copy -> upgraded *quarantined* copy.
# Runs only with the private ephemeral PG14 helper, with no network listeners.
set -euo pipefail
umask 077
ulimit -c 0
cd "$(dirname "$0")"
source ../../deploy/tests/private-pg.sh
[[ "$PGHOST" == /tmp/jkc01-pg.* && "$PGUSER" == jkc_synthetic && "$PGPORT" == 25431 ]]
for tool in pg_dump pg_restore; do
  [[ "$("$tool" --version)" == *" 14."* ]] || { echo "PG14 client tools required" >&2; exit 2; }
done
migrations=../../../crates/identity/migrations
export PGOPTIONS='-c client_min_messages=warning -c statement_timeout=10000 -c lock_timeout=500'
psql01 -c "CREATE DATABASE legacy_fixture"
psql01 -c "CREATE DATABASE legacy_recovery"
psql01 -c "CREATE DATABASE v4_recovery"
psql01 -d legacy_fixture -f "$migrations/0001_identity.sql" >/dev/null
# Match the seven-table pre-migration footprint. No management objects existed.
sed '/^CREATE TABLE IF NOT EXISTS jkc_identity.account_closures/,$d' "$migrations/0002_management.sql" |
   psql01 -d legacy_fixture >/dev/null
psql01 -d legacy_fixture -f "$migrations/0003_sync_mail.sql" >/dev/null
psql01 -d legacy_fixture <<'SQL'
SET search_path=pg_catalog,jkc_identity;
INSERT INTO accounts(id,email,nickname,password_hash,state)
SELECT ('00000000-0000-4000-8000-'||lpad(n::text,12,'0'))::uuid, concat('test-',n,'@example.invalid'),
   'synthetic', CASE WHEN n<=23 THEN 'not-a-credential' END,
   CASE WHEN n<=23 THEN 'active' ELSE 'pending' END FROM generate_series(1,29) f(n);
INSERT INTO legacy(account_id,source,source_role,source_status,snapshot,confirmed,source_revision)
SELECT id,'fixture',role,state,'{}',state='active',sha256(convert_to(id::text,'UTF8')) FROM accounts;
INSERT INTO watchlist(account_id,fund_code)
SELECT ('00000000-0000-4000-8000-'||lpad((n%8+1)::text,12,'0'))::uuid,lpad(n::text,6,'0')
FROM generate_series(1,97) s(n);
SQL
shape="SELECT count(DISTINCT table_name),count(*) FROM information_schema.columns WHERE table_schema='jkc_identity'"
counts="SELECT count(*),count(*) FILTER (WHERE state='active'),count(*) FILTER (WHERE state='pending'),
    count(*) FILTER (WHERE state='pending' AND password_hash IS NOT NULL),
    count(*) FILTER (WHERE role<>'user'),(SELECT count(*) FROM jkc_identity.sessions),
    (SELECT count(*) FROM jkc_identity.watchlist),(SELECT count(DISTINCT account_id) FROM jkc_identity.watchlist),
    (SELECT count(*) FROM jkc_identity.legacy WHERE confirmed)
    FROM jkc_identity.accounts"
verify_records() {
  [[ "$(psql01 -d "$1" -c "$counts")" == '29|23|6|0|0|0|97|8|23' ]]
}
recover() {
  local path="$PGHOST/$2.dump"
  [[ ! -e "$path" ]]
  pg_dump -w -Fc --no-owner --no-acl --schema=jkc_identity --dbname="$1" -f "$path"
  [[ "$(stat -c %a "$path")" == 600 ]]
  sha256sum "$path" >"$path.sha256"
  sha256sum -c --status "$path.sha256"
  pg_restore -l "$path" >/dev/null
  pg_restore -w -1 --exit-on-error --no-owner --no-privileges --dbname="$2" "$path"
  verify_records "$2"
}
[[ "$(psql01 -d legacy_fixture -c "$shape")" == '7|36' ]]
verify_records legacy_fixture
recover legacy_fixture legacy_recovery
[[ "$(psql01 -d legacy_recovery -c "$shape")" == '7|36' ]]
psql01 -d legacy_recovery -f ../schema.sql >/dev/null
psql01 -d legacy_recovery -f ../schema.sql >/dev/null
verify_records legacy_recovery
recover legacy_recovery v4_recovery
for d in legacy_recovery v4_recovery; do
  [[ "$(psql01 -d "$d" -c "SELECT count(*) FROM jkc_identity.import_state WHERE NOT sealed AND generation=1")" == 1 ]]
  [[ "$(psql01 -d "$d" -c "SELECT count(*) FROM jkc_identity.accounts WHERE created_at IS NOT NULL")" == 0 ]]
  [[ "$(psql01 -d "$d" -c "SELECT (SELECT count(*) FROM jkc_identity.mail_allowance),(SELECT count(*) FROM jkc_identity.account_closures),(SELECT count(*) FROM jkc_identity.audit)")" == '0|0|0' ]]
done
# Reversal means leaving the new DB disconnected and returning to the intact
# original, never dropping or editing columns on the source to reverse a change.
[[ "$(psql01 -d legacy_fixture -c "$shape")" == '7|36' ]]
verify_records legacy_fixture
echo 'PASS legacy schema, verified cold restore x2, repeat upgrade, blocked publication, original intact'
