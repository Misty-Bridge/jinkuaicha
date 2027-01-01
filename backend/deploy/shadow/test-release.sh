#!/usr/bin/env bash
# Prove the projection is the sole new read surface. Only synthetic PG14.
set -euo pipefail
umask 077
ulimit -c 0
cd "$(dirname "$0")/../.."
source deploy/tests/private-pg.sh
[[ $PGDATABASE = postgres && $PGUSER = jkc_synthetic && $PGHOST == /tmp/jkc01-pg.* ]]
psql01 -f storage/schema.sql -f storage/archive.sql -f ingest/schema.sql -f ingest/worker.sql -f storage/market-release.sql >/dev/null
psql01 -c 'REVOKE CREATE ON SCHEMA public FROM PUBLIC'
install -m0444 deploy/shadow/{prepare.sql,withdraw.sql} storage/service-grants.sql "$PGHOST"
empty() { [[ "$(psql01 -c "select count(*) from pg_roles where rolname='jkc_b1_shadow'")" == 0 ]]; }
bad_view() { if psql01 -f "$PGHOST/prepare.sql" >/dev/null 2>&1;then exit 12;fi
  empty
}
psql01 -c "GRANT SELECT ON public.jkc_market_release TO PUBLIC"
bad_view
psql01 -c "REVOKE SELECT ON public.jkc_market_release FROM PUBLIC; ALTER VIEW public.jkc_market_release RESET (security_barrier);"
bad_view
psql01 -c "ALTER VIEW public.jkc_market_release SET (security_barrier=true); ALTER VIEW public.jkc_market_release RENAME COLUMN day TO trade_day"
bad_view
psql01 -c "ALTER VIEW public.jkc_market_release RENAME COLUMN trade_day TO day;"
psql01 -c "CREATE OR REPLACE VIEW public.jkc_market_release WITH(security_barrier=true) AS
 SELECT day,phase,batch_id,generated_at,quotes AS payload,meta,repeat('1',64) as packet_sha256
 FROM public.jkc_ingest_quote WHERE false"
bad_view
psql01 -f storage/market-release.sql >/dev/null
psql01 -c "GRANT SELECT ON public.jkc_ingest_quote TO PUBLIC"
if psql01 -f "$PGHOST/prepare.sql" >/dev/null 2>&1; then exit 13; fi
[[ $(psql01 -c "select rolcanlogin from pg_roles where rolname='jkc_b1_shadow'") == f ]]
psql01 -f "$PGHOST/withdraw.sql" >/dev/null
empty
psql01 -c 'REVOKE SELECT ON public.jkc_ingest_quote FROM PUBLIC'
psql01 -f "$PGHOST/prepare.sql" >/dev/null
[[ $(psql01 -c "select rolcanlogin,has_table_privilege(rolname,'public.jkc_market_release','SELECT') from pg_roles where rolname='jkc_b1_shadow'") == 't|t' ]]
[[ $(psql01 -c "SELECT count(*) FROM pg_class c WHERE c.relnamespace='public'::regnamespace AND c.relkind='r' AND c.relname LIKE 'jkc_ingest_%' AND has_any_column_privilege('jkc_b1_shadow',c.oid,'SELECT,INSERT,UPDATE,REFERENCES')") == 0 ]]
psql01 -f "$PGHOST/withdraw.sql" >/dev/null
empty
# Registration is optional during the transition. If present, only its three
# signed metadata columns can be visible. Never grant source bodies or probes.
psql01 -c 'CREATE VIEW public.jkc_calendar_release AS SELECT 2027 AS trade_year'
bad_view
psql01 -c 'DROP VIEW public.jkc_calendar_release'
psql01 -f calendar/schema.sql >/dev/null
psql01 -c "GRANT SELECT(sse_body) ON public.jkc_calendar_release TO PUBLIC"
bad_view
psql01 -c "REVOKE SELECT(sse_body) ON public.jkc_calendar_release FROM PUBLIC"
psql01 -c "ALTER TABLE public.jkc_calendar_release ALTER COLUMN manifest DROP NOT NULL"
bad_view
psql01 -c "ALTER TABLE public.jkc_calendar_release ALTER COLUMN manifest SET NOT NULL"
psql01 -f "$PGHOST/prepare.sql" >/dev/null
[[ $(psql01 -c "SELECT string_agg(attname,',' ORDER BY attnum) FROM pg_attribute WHERE attrelid='public.jkc_calendar_release'::regclass
    AND attnum>0 AND NOT attisdropped AND has_column_privilege('jkc_b1_shadow',attrelid,attnum,'SELECT')") == trade_year,version,manifest ]]
[[ $(psql01 -c "SELECT has_any_column_privilege('jkc_b1_shadow','public.jkc_calendar_probe','SELECT')") == f ]]
psql01 -f "$PGHOST/withdraw.sql" >/dev/null
empty
echo "guard passed view, fallback, raw isolation, exact calendar metadata, retirement"
