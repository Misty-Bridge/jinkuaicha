-- Stop the dedicated worker outside PostgreSQL first. Never terminate other sessions.
-- NOLOGIN is committed separately even if an unexpected grant prevents final cleanup.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path=pg_catalog;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
DO $guard$
BEGIN
  IF inet_client_addr() IS NOT NULL OR to_regclass('public.jkc_ingest_job') IS NULL
    OR to_regnamespace('jkc_identity') IS NOT NULL
    OR (SELECT count(*) FROM pg_roles WHERE rolname='jkc_market_worker'
         AND NOT rolsuper AND NOT rolcreaterole AND NOT rolcreatedb AND NOT rolreplication
         AND NOT rolbypassrls AND NOT rolinherit AND rolconnlimit=2
         AND shobj_description(oid,'pg_authid')='jkc:market-ingest:market-only:1')<>1
  THEN RAISE EXCEPTION 'unexpected market worker'; END IF;
END $guard$;
ALTER ROLE jkc_market_worker NOLOGIN;
ALTER ROLE jkc_market_worker SET default_transaction_read_only=on;
COMMIT;
BEGIN;
SET LOCAL search_path=pg_catalog;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
DO $guard$
BEGIN
 IF EXISTS (SELECT FROM pg_stat_activity WHERE usename='jkc_market_worker')
  OR EXISTS (SELECT FROM pg_auth_members WHERE member='jkc_market_worker'::regrole OR roleid='jkc_market_worker'::regrole)
  OR EXISTS (SELECT FROM pg_locks WHERE locktype='advisory' AND granted
       AND database=(SELECT oid FROM pg_database WHERE datname=current_database())
       AND classid=1246446381 AND objid=3 AND objsubid=2)
 THEN RAISE EXCEPTION 'worker still active or role shared'; END IF;
END $guard$;
REVOKE SELECT, INSERT, UPDATE, DELETE ON TABLE
  public.trade_calendar,
  public.archive_daily,
  public.job_log,
  public.jkc_archive_authority,
  public.jkc_archive_revision,
  public.fund_category,
  public.fund_info,
  public.fund_fee,
  public.fund_holdings,
  public.fund_daily,
  public.fund_asset_map,
  public.asset_master,
  public.asset_daily,
  public.fund_est_nav,
  public.jkc_ingest_job,
  public.jkc_ingest_attempt,
  public.jkc_ingest_recheck,
  public.jkc_ingest_issue,
  public.jkc_ingest_fact,
  public.jkc_ingest_info,
  public.jkc_ingest_listing,
  public.jkc_ingest_addition,
  public.jkc_ingest_roster,
  public.jkc_ingest_probe,
  public.jkc_ingest_quote,
  public.jkc_ingest_nav_order,
  public.jkc_ingest_observation,
  public.jkc_ingest_original,
  public.jkc_ingest_zero,
  public.jkc_ingest_adjusted,
  public.jkc_ingest_adjusted_check,
  public.jkc_ingest_estimate,
  public.jkc_ingest_est_slot,
  public.jkc_ingest_pause
  FROM jkc_market_worker;
-- Old, non-cutover rehearsal packages do not create this table.
SELECT 'REVOKE SELECT,INSERT ON public.jkc_ingest_cutover FROM jkc_market_worker'
    WHERE to_regclass('public.jkc_ingest_cutover') IS NOT NULL \gexec
REVOKE USAGE ON SCHEMA public FROM jkc_market_worker;
SELECT format('REVOKE CONNECT ON DATABASE %I FROM jkc_market_worker',current_database()) \gexec
DROP ROLE jkc_market_worker;
COMMIT;
