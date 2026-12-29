-- Administrator step on a previously reviewed market cluster. No service is started.
-- Run exactly once, before the approved release's worker-market-grants.sql.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
SET LOCAL search_path=pg_catalog;
DO $guard$
BEGIN
 IF current_setting('server_version_num')::int/10000<>14 OR pg_is_in_recovery()
    OR inet_client_addr() IS NOT NULL OR to_regnamespace('jkc_identity') IS NOT NULL
    OR has_schema_privilege('public','public','CREATE')
    OR EXISTS (SELECT 1 FROM pg_roles WHERE rolname='jkc_market_worker')
    OR EXISTS (SELECT 1 FROM pg_stat_activity WHERE datname=current_database()
               AND application_name='jkc_market_worker')
    OR EXISTS (SELECT 1 FROM unnest(ARRAY['trade_calendar','fund_category','fund_info','fund_daily',
               'fund_est_nav','archive_daily','archive_activation','jkc_archive_revision',
               'jkc_archive_excerpt_release','jkc_archive_authority','jkc_ingest_job','jkc_ingest_pause']) n
               WHERE to_regclass('public.'||n) IS NULL)
 THEN RAISE EXCEPTION 'market worker prerequisites'; END IF;
END $guard$;
CREATE ROLE jkc_market_worker NOLOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE
  NOREPLICATION NOBYPASSRLS CONNECTION LIMIT 2 PASSWORD NULL;
COMMENT ON ROLE jkc_market_worker IS 'jkc:market-ingest:market-only:1';
ALTER ROLE jkc_market_worker SET default_transaction_read_only=on;
ALTER ROLE jkc_market_worker SET search_path=pg_catalog,public;
ALTER ROLE jkc_market_worker SET timezone='Asia/Shanghai';
ALTER ROLE jkc_market_worker SET statement_timeout='1800ms';
ALTER ROLE jkc_market_worker SET lock_timeout='120ms';
ALTER ROLE jkc_market_worker SET idle_in_transaction_session_timeout='4000ms';
ALTER ROLE jkc_market_worker SET work_mem='2MB';
ALTER ROLE jkc_market_worker SET max_parallel_workers_per_gather=0;
ALTER ROLE jkc_market_worker SET jit=off;
SELECT format('GRANT CONNECT ON DATABASE %I TO jkc_market_worker',current_database()) \gexec
COMMIT;
