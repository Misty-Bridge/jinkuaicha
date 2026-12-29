#!/usr/bin/env bash
# Run from a Linux environment with PG14 binaries in PATH. Only the disposable cluster is used.
set -euo pipefail
cd "$(dirname "$0")"
source ../tests/private-pg.sh
psql01 <<'SQL'
CREATE TABLE public.fund_est_nav (id int, trade_date date) WITH (fillfactor=85);
INSERT INTO public.fund_est_nav SELECT n,'2001-12-22' FROM generate_series(1,10000) AS n;
SQL
sleep 0.8
psql01 -c 'ANALYZE public.fund_est_nav'
sleep 0.65
psql01 -c "INSERT INTO public.fund_est_nav SELECT n,'2001-12-23' FROM generate_series(1,320) AS n"
sleep 0.85
profile() {
  psql01 -f estimate_profile.sql | python3 -IB -c 'import json,sys
p=json.load(sys.stdin)
print(p[sys.argv[1]])' "$1"
}
fp="$(profile fingerprint)"
[[ "$fp" =~ ^[0-9a-f]{64}$ ]]
test "$(profile override)" = None
test "$(profile modified)" = 320
apply() {
  local cmd="$1" key="$2" end="${3:-COMMIT}"
  psql01 <<SQL
BEGIN;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
SET LOCAL idle_in_transaction_session_timeout='4s';
SET LOCAL jkc.estimate_table='$key';
SET LOCAL jkc.estimate_action='$cmd';
\i estimate_factor.sql
$end;
SQL
}
deny() { if "$@" >/dev/null 2>&1; then echo 'expected rejection' >&2; exit 1; fi; }
deny psql01 -f estimate_factor.sql
deny apply bad "$fp"
deny apply tighten "$(printf '%064d' 1)"
deny apply restore "$fp"
apply tighten "$fp" ROLLBACK
test "$(profile override)" = None
# An independent lock must fail closed before any parameter change.
psql01 -c 'BEGIN;LOCK TABLE public.fund_est_nav IN SHARE UPDATE EXCLUSIVE MODE;SELECT pg_sleep(1.4);ROLLBACK' >/dev/null &
lock=$!
sleep 0.25
deny apply tighten "$fp"
wait "$lock"
test "$(profile override)" = None
apply tighten "$fp"
test "$(profile override)" = 0.02
deny apply tighten "$fp"
apply restore "$fp"
test "$(profile override)" = None
deny apply restore "$fp"
psql01 -c "ALTER TABLE public.fund_est_nav SET (autovacuum_analyze_scale_factor=0.04)"
deny apply restore "$fp"
deny apply tighten "$fp"
psql01 -c "ALTER TABLE public.fund_est_nav RESET (autovacuum_analyze_scale_factor)"
psql01 -c 'ANALYZE public.fund_est_nav'
sleep 0.7
deny apply tighten "$fp"
test "$(psql01 -c "SELECT reloptions FROM pg_class WHERE oid='public.fund_est_nav'::regclass")" = '{fillfactor=85}'
test "$(psql01 -c 'SELECT count(*) FROM public.fund_est_nav')" = 10320
echo 'PASS PG14 estimate profile, no approval, drift, busy, interruption, apply, reset, trigger guard, row count'
