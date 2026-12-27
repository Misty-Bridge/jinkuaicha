-- For an administrator in the isolated market DB only. Never run at worker startup.
-- Pre-create jkc_ingest as a dedicated non-owner LOGIN with CONNECTION LIMIT 1.
-- The database administrator must grant USAGE (not CREATE) on public separately.
-- Run as the NOLOGIN owner of public.fund_snapshot, after market/schema.sql and ingest/schema.sql.
BEGIN;
DO $guard$
BEGIN
 IF current_database() NOT IN ('jkc_market','jkc_market_replay') OR inet_server_addr() IS NOT NULL
    OR current_setting('port')<>'55439'
    OR current_setting('server_version_num')::int NOT BETWEEN 140000 AND 149999
    OR NOT EXISTS(SELECT FROM pg_class c JOIN pg_roles r ON r.oid=c.relowner
       WHERE c.oid='public.fund_snapshot'::regclass AND c.relkind='m'
       AND r.rolname=current_user AND NOT r.rolcanlogin AND NOT r.rolsuper)
    OR NOT EXISTS(SELECT FROM pg_roles WHERE rolname='jkc_ingest' AND rolcanlogin AND rolconnlimit=1
       AND NOT (rolsuper OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls OR rolinherit))
 THEN RAISE EXCEPTION 'invalid deployment target'; END IF;
END $guard$;
CREATE SCHEMA IF NOT EXISTS jkc_publish;
REVOKE ALL ON SCHEMA jkc_publish FROM PUBLIC;
CREATE TABLE IF NOT EXISTS jkc_publish.rounds (
    job text NOT NULL, slot timestamp NOT NULL, expected_count integer NOT NULL,
    completed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(job,slot)
);
ALTER TABLE jkc_publish.rounds ADD COLUMN IF NOT EXISTS roster_sha256 text
    CHECK(roster_sha256 ~ '^[0-9a-f]{64}$');
CREATE OR REPLACE FUNCTION jkc_publish.refresh_snapshot() RETURNS void
    LANGUAGE plpgsql SECURITY DEFINER SET search_path = pg_catalog,pg_temp
    AS $body$
    BEGIN
      REFRESH MATERIALIZED VIEW CONCURRENTLY public.fund_snapshot;
    END
    $body$;
REVOKE ALL ON FUNCTION jkc_publish.refresh_snapshot() FROM PUBLIC;
GRANT USAGE ON SCHEMA jkc_publish TO jkc_ingest;
GRANT EXECUTE ON FUNCTION jkc_publish.refresh_snapshot() TO jkc_ingest;
GRANT SELECT,INSERT ON jkc_publish.rounds TO jkc_ingest;
GRANT SELECT(code,trade_date,close,nav,premium_rate,amount,volume) ON public.fund_snapshot TO jkc_ingest;
GRANT SELECT ON public.fund_category,public.fund_info,public.trade_calendar TO jkc_ingest;
GRANT SELECT,INSERT,UPDATE ON public.ingest_point,public.fund_daily,public.fund_fee TO jkc_ingest;
GRANT SELECT,INSERT,UPDATE(status,collected,requests,retries,finished_at) ON public.ingest_download TO jkc_ingest;
COMMIT;
