#!/bin/bash
# Dedicated PG14 sockets. No inherited production connection or database names.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${JKC_PG14:?path to pg14 binaries}" "${BUILD:?isolated build dir}"
base=$(mktemp -d /tmp/ingest-pg-XXXXXXXX)
aspg=()
if [ "$(id -u)" = 0 ]; then chown nobody "$base"; aspg=(runuser -u nobody --); fi
cleanup() {
    if [ -f "$base/db/postmaster.pid" ]; then
        "${aspg[@]}" "$JKC_PG14/pg_ctl" -D "$base/db" -m immediate -w stop >/dev/null || return 1
    fi
    [[ $base =~ ^/tmp/ingest-pg-[a-zA-Z0-9]{8}$ ]] && rm -r -- "$base"
}
trap cleanup EXIT
"${aspg[@]}" "$JKC_PG14/initdb" -D "$base/db" -U test_fixture -A trust --locale=C -E UTF8 >/dev/null
"${aspg[@]}" "$JKC_PG14/pg_ctl" -w -D "$base/db" -l "$base/pg.log" \
    -o "-h '' -k $base -p 25434 -c timezone=UTC" start >/dev/null
pg=(psql -v ON_ERROR_STOP=1 -q -X -h "$base" -p 25434 -U test_fixture)
"${pg[@]}" -d postgres -c "CREATE ROLE test_ingest LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT NOBYPASSRLS"
"${pg[@]}" -d postgres -c "CREATE ROLE test_market LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT NOBYPASSRLS"
setup_pg() {
    local dbname=$1 grants=worker-grants.sql role=test_ingest
    if [[ $dbname = test_ownership || $dbname = test_profile || $dbname = test_cutover ]]; then grants=worker-market-grants.sql; role=test_market; fi
    "${pg[@]}" -d postgres -c "CREATE DATABASE $dbname"
    "${pg[@]}" -d "$dbname" -c "REVOKE CREATE ON SCHEMA public FROM PUBLIC; REVOKE TEMPORARY ON DATABASE $dbname FROM PUBLIC" \
        -f ../storage/schema.sql -f schema.sql -f worker.sql -f ../storage/archive.sql \
        -v worker="$role" -f "$grants"
    local restricted
    restricted=$(psql -qAtX -h "$base" -p 25434 -U "$role" -d "$dbname" -c "
        SELECT NOT (rolsuper OR rolcreatedb OR rolcreaterole OR rolbypassrls)
          AND NOT has_schema_privilege('public','CREATE')
          AND NOT has_database_privilege(current_database(),'TEMP')
          AND NOT has_table_privilege('jkc_archive_revision','UPDATE,DELETE,TRUNCATE')
          AND NOT has_table_privilege('jkc_archive_excerpt_release','INSERT,UPDATE,DELETE')
          AND NOT has_table_privilege('jkc_archive_authority','INSERT,UPDATE,DELETE')
          AND NOT has_table_privilege('user_alert','SELECT,INSERT,UPDATE,DELETE')
          AND NOT has_table_privilege('trade_calendar','UPDATE')
          AND NOT has_column_privilege('jkc_ingest_original','body','UPDATE')
          AND has_column_privilege('jkc_ingest_recheck','claimed_at','UPDATE')
         FROM pg_roles WHERE rolname=current_user")
    [[ $restricted == t ]] || { echo "unexpected worker permissions"; exit 1; }
    echo "isolated PG14 $dbname: restricted ingestion role"
}
run_fixture() {
    "$@" || { tail -26 "$base/pg.log" | cut -c 1-240; exit 1; }
}
if [ -x "$BUILD/ingest/jkc_ingest_takeover" ]; then
    setup_pg test_cutover
    "${pg[@]}" -d test_cutover -v worker=test_ingest -f worker-grants.sql
    "$BUILD/ingest/jkc_ingest_takeover" "$base"
fi
setup_pg test_ingest
setup_pg test_recovery
setup_pg test_profile
export JKC_TEST_RECOVERY=1
if [ -x "$BUILD/ingest/jkc_ingest_lease" ]; then
    setup_pg test_lease
    run_fixture "$BUILD/ingest/jkc_ingest_lease" "$base"
fi
if [ -x "$BUILD/ingest/jkc_ingest_ownership" ]; then
    setup_pg test_ownership
    run_fixture "$BUILD/ingest/jkc_ingest_ownership" "$base"
fi
run_fixture "$BUILD/ingest/jkc_ingest_tests" --synthetic "$base"
test_cli="$BUILD/ingest/jkc_worker"
if [ -x "$BUILD/ingest/jkc_worker_fixture" ]; then
    test_cli="$BUILD/ingest/jkc_worker_fixture"
    echo "Using historical fixtures only. Test the certified worker separately."
fi
if [ -x "$test_cli" ]; then
    cli() {
        JKC_DATABASE_URL="host=$base port=25434 user=test_ingest dbname=test_ingest" \
            JKC_INGEST_ENABLED=0 JKC_INGEST_ARCHIVE_ENABLED=1 "$test_cli" "$@"
    }
    "${pg[@]}" -d postgres -c "CREATE DATABASE test_empty"
    inspect_empty() {
        JKC_DATABASE_URL="host=$base port=25434 user=test_ingest dbname=test_empty" \
            JKC_INGEST_ENABLED=0 "$test_cli" --preflight 2024-12-24
    }
    inspect_empty | grep -q '"mode":"unprovisioned"'
    "${pg[@]}" -d test_empty -f ../storage/schema.sql
    inspect_empty | grep -q '"mode":"legacy_only"'
    "${pg[@]}" -d test_empty -f schema.sql
    inspect_empty | grep -q '"mode":"incomplete"'
    cli --preflight 2026-12-30 | tee "$base/preflight" | grep -q '"can_start":true' || { cat "$base/preflight";exit 1; }
    cli --status 2026-12-30 | grep -q '"jobs"'
    cli --plan 2026-12-29 | grep -q '"realtime"'
    cli --inspect-info 2026-12-29 510010 | grep -q '"existing":\["510010"\]'
    if cli --run >/dev/null 2>&1; then echo 'writer switch ignored'; exit 1; fi
    if echo '{}' | cli --check-evidence 2026-12-29 >/dev/null 2>&1; then echo 'empty evidence accepted'; exit 1; fi
    echo "PASS CLI read paths and disabled writer"
fi
if [ -x "$BUILD/ingest/jkc_ingest_day" ] && [ "${JKC_FAST:-0}" != 1 ]; then
    setup_pg test_trading_day
    run_fixture "$BUILD/ingest/jkc_ingest_day" "$base"
fi
