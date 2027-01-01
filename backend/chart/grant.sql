-- Execute once as DBA in the named market database. Never alter an existing role.
BEGIN;
SET LOCAL lock_timeout='250ms';
SET LOCAL statement_timeout='2500ms';
CREATE ROLE jkc_chart_reader LOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS CONNECTION LIMIT 3;
ALTER ROLE jkc_chart_reader SET default_transaction_read_only=on;
ALTER ROLE jkc_chart_reader SET search_path=pg_catalog;
GRANT USAGE ON SCHEMA public TO jkc_chart_reader;
GRANT SELECT(code,trade_date,close,nav,nav_date,volume,amount,change_pct,float_share,turnover_rate,data_source) ON public.fund_daily TO jkc_chart_reader;
GRANT SELECT(code,trade_date,est_nav,est_change_pct,nav,snapshot_time) ON public.fund_est_nav TO jkc_chart_reader;
COMMIT;
