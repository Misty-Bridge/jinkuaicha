-- Revoke only the ephemeral market reader. Open sessions must drain first.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
SET LOCAL search_path=pg_catalog;
DO $guard$
BEGIN
  IF (SELECT count(*) FROM pg_roles WHERE rolname='jkc_b1_shadow'
        AND NOT rolsuper AND NOT rolcreaterole AND NOT rolcreatedb AND NOT rolinherit
        AND NOT rolreplication AND NOT rolbypassrls AND rolconnlimit=2
        AND shobj_description(oid,'pg_authid')='jkc:market-shadow:1')<>1 OR
        to_regclass('public.fund_daily') IS NULL OR to_regnamespace('jkc_identity') IS NOT NULL THEN
      RAISE EXCEPTION 'unknown role or database';
  END IF;
END $guard$;
ALTER ROLE jkc_b1_shadow NOLOGIN;
COMMIT;
BEGIN;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
SET LOCAL search_path=pg_catalog;
DO $guard$
BEGIN
  IF EXISTS(SELECT 1 FROM pg_stat_activity WHERE usename='jkc_b1_shadow') THEN
    RAISE EXCEPTION 'close shadow first';
  END IF;
END $guard$;
SELECT format('REVOKE SELECT ON TABLE public.%I FROM jkc_b1_shadow',relname)
  FROM pg_class WHERE relnamespace='public'::regnamespace AND relkind IN ('r','p','m','v') AND
        relname IN ('fund_info','fund_category','fund_fee','fund_daily','trade_calendar','jkc_calendar_release','jkc_market_release','jkc_ingest_quote',
                    'jkc_ingest_estimate','fund_holdings','fund_est_nav','asset_master','asset_daily','fund_asset_map')
  ORDER BY relname \gexec
REVOKE USAGE ON SCHEMA public FROM jkc_b1_shadow;
SELECT format('REVOKE CONNECT ON DATABASE %I FROM jkc_b1_shadow',current_database()) \gexec
DROP ROLE jkc_b1_shadow;
COMMIT;
