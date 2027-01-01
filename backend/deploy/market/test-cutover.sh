#!/usr/bin/env bash
# Run the exact worker and reviewer only against a newly-created synthetic PG14.
set -euo pipefail
ulimit -c 0
umask 077
[[ ( $# == 3 || ( $# == 4 && $4 == --legacy-signals ) ) && $2 =~ ^[a-f0-9]{64}$ ]]
bundle=$(realpath -- "$1")
[[ $(sha256sum "$bundle/SHA256SUMS" | cut -d' ' -f1) == "$2" ]]
(
    cd "$bundle"
    for f in jkc_worker sql/{ingest-schema,worker,worker-market-grants,archive-schema}.sql; do
        [[ -f "$f" && ! -L "$f" && $(awk -v f="$f" '$2==f {count++} END {print count+0}' SHA256SUMS) == 1 ]]
    done
    [[ $(wc -l < SHA256SUMS) == 5 ]]
    sha256sum -c --strict SHA256SUMS >/dev/null
)
review=$(realpath -- "$3")
[[ -x $review ]]
cd "$(dirname "$0")/../.."
source deploy/tests/private-pg.sh
unset JKC_DATABASE_URL JKC_INGEST_ARCHIVE_ENABLED JKC_INGEST_ENABLED JKC_SLOW_SUMMARY
export PGAPPNAME=jkc_synthetic_shift
[[ "$PGHOST" == /tmp/jkc01-pg.* && "$PGUSER" == jkc_synthetic && "$PGPORT" == 25431 ]]
install -m 0555 "$bundle/jkc_worker" "$PGHOST/worker"
src=deploy/market
role=jkc_market_worker
sql="$bundle/sql"
install -m0555 "$review" "$PGHOST/handoff"
install -m0444 "$src/test-cutover.py" "$PGHOST/integration.py"
psql01 -f storage/schema.sql -f "$sql/archive-schema.sql" -f "$sql/ingest-schema.sql" -f "$sql/worker.sql" >/dev/null
psql01 -c "REVOKE CREATE ON SCHEMA public FROM PUBLIC"
psql01 -f "$src/role.sql" >/dev/null
psql01 -v worker="$role" -f "$sql/worker-market-grants.sql" >/dev/null
psql01 -f "$src/precheck-cutover.sql" >/dev/null
psql01 -f calendar/schema.sql >/dev/null
python3 -IB deploy/market/test-calendar.py |psql01 >/dev/null
psql01 -c "GRANT SELECT(trade_year,version,manifest,sse_body,szse_body) ON jkc_calendar_release TO $role" >/dev/null
psql01 -c "GRANT SELECT(singleton,activated_at) ON archive_activation TO $role;GRANT SELECT(due_at) ON archive_daily TO $role;"
psql01 -c "INSERT INTO trade_calendar SELECT k::date,v::boolean FROM jkc_calendar_release,LATERAL jsonb_each_text(manifest->'days') dst(k,v);"
psql01 -c "ALTER ROLE $role LOGIN; ALTER ROLE $role SET default_transaction_read_only=off"
(
    cd "$PGHOST"
    "${owner[@]}" python3 -IB "$PGHOST/integration.py" "${@:4}"
)
psql01 -c "ALTER ROLE $role SET default_transaction_read_only=on"
 psql01 -c "REVOKE SELECT(singleton,activated_at) ON archive_activation FROM $role;REVOKE SELECT(due_at) ON archive_daily FROM $role;REVOKE SELECT(trade_year,version,manifest,sse_body,szse_body) ON jkc_calendar_release FROM $role;"
psql01 -f "$src/precheck-cutover.sql" >/dev/null
psql01 -f "$src/withdraw.sql" >/dev/null
[[ $(psql01 -c "SELECT count(*) FROM pg_roles WHERE rolname='$role'") == 0 ]]
echo 'PASS test role fully withdrawn'
