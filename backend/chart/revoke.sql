-- After traffic is restored to the original endpoint, reader stopped and exact role ownership checked.
BEGIN;
SET LOCAL lock_timeout='250ms';
SET LOCAL statement_timeout='2500ms';
REVOKE SELECT(code,trade_date,close,nav,nav_date,volume,amount,change_pct,float_share,turnover_rate,data_source) ON public.fund_daily FROM jkc_chart_reader;
REVOKE SELECT(code,trade_date,est_nav,est_change_pct,nav,snapshot_time) ON public.fund_est_nav FROM jkc_chart_reader;
REVOKE USAGE ON SCHEMA public FROM jkc_chart_reader;
DROP ROLE jkc_chart_reader;
COMMIT;
