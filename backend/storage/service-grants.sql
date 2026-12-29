-- Run separately in each service DB using psql -v profile=... -v target_role=...
-- Existing isolated roles only. This script adds privileges and does not replace
-- a review of inherited, public or already granted privileges.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path=pg_catalog;
SET LOCAL lock_timeout='500ms';
SET LOCAL statement_timeout='3s';
SELECT count(*)=1 AND bool_and(NOT rolsuper AND NOT rolcreaterole AND NOT rolcreatedb
        AND NOT rolreplication AND NOT rolbypassrls AND rolname<>current_user
        AND NOT EXISTS (SELECT FROM pg_database WHERE datname=current_database() AND datdba=r.oid)
        AND NOT EXISTS (SELECT FROM pg_auth_members WHERE member=r.oid)
        AND NOT EXISTS (SELECT FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace
            WHERE c.relowner=r.oid AND n.nspname IN ('public','jkc_identity','jkc_modules')))
        AND :'profile' IN ('market','observer','verifier','rules','evaluate') AS valid_role,
        :'profile' IN ('market','observer') AS market_source,
        :'profile'='market' AS public_api, :'profile'='observer' AS diagnostics,
        :'profile'='verifier' AS session_verifier,
        :'profile' IN ('rules','evaluate') AS modules, :'profile'='evaluate' AS evaluate
  FROM pg_roles r WHERE rolname=:'target_role' \gset
\if :valid_role
\else
    SELECT 1/0 AS invalid_service_role;
\endif

\if :market_source
    GRANT USAGE ON SCHEMA public TO :"target_role";
    GRANT SELECT(code,name,fund_type,market,aum,index_code,redeem_days) ON public.fund_info TO :"target_role";
    GRANT SELECT(code,category) ON public.fund_category TO :"target_role";
    GRANT SELECT(code,purchase_fee_rate,redemption_fee_rate,purchase_limit,purchase_status,redeem_status,fetched_at)
        ON public.fund_fee TO :"target_role";
    GRANT SELECT(code,trade_date,open,high,low,close,volume,amount,nav,nav_date,nav_type,data_source,
                 float_share,total_share,turnover_rate,change_pct,suspension_status)
        ON public.fund_daily TO :"target_role";
    GRANT SELECT(trade_date,is_trading) ON public.trade_calendar TO :"target_role";
    SELECT to_regclass('public.jkc_ingest_quote') IS NOT NULL AS quotes,
           to_regclass('public.jkc_ingest_estimate') IS NOT NULL AS estimates,
           to_regclass('public.jkc_ingest_job') IS NOT NULL AS jobs \gset
    \if :quotes
        GRANT SELECT(day,phase,batch_id,generated_at,quotes,meta)
            ON public.jkc_ingest_quote TO :"target_role";
    \endif
    \if :estimates
        GRANT SELECT(day,batch_id,generated_at,data,meta)
            ON public.jkc_ingest_estimate TO :"target_role";
    \endif
    \if :public_api
        GRANT SELECT(fetch_batch_id) ON public.fund_daily TO :"target_role";
        GRANT SELECT(code,quarter,report_date,holdings,updated_at) ON public.fund_holdings TO :"target_role";
        GRANT SELECT(code,trade_date,nav,est_nav,est_change_pct,holdings_contrib,index_contrib,
                     coverage,snapshot_time) ON public.fund_est_nav TO :"target_role";
        GRANT SELECT(code,name,asset_type,market,updated_at) ON public.asset_master TO :"target_role";
        -- Optional OHLC columns are read through a row JSON projection on legacy databases.
        GRANT SELECT ON public.asset_daily TO :"target_role";
        GRANT SELECT(fund_code,asset_code,report_date,weight) ON public.fund_asset_map TO :"target_role";
    \endif
    \if :diagnostics
        GRANT SELECT(fetch_batch_id,premium_rate) ON public.fund_daily TO :"target_role";
        \if :jobs
            GRANT SELECT(kind,day,state,due_at,deadline,updated_at,lease_until)
                ON public.jkc_ingest_job TO :"target_role";
        \endif
    \endif
\endif

\if :session_verifier
    GRANT USAGE ON SCHEMA jkc_identity TO :"target_role";
    GRANT SELECT(id,state,role) ON jkc_identity.accounts TO :"target_role";
    GRANT SELECT(digest,account_id,expires_at) ON jkc_identity.sessions TO :"target_role";
    GRANT SELECT(account_id) ON jkc_identity.account_closures TO :"target_role";
    GRANT SELECT(sealed) ON jkc_identity.import_state TO :"target_role";
\endif

\if :modules
    GRANT USAGE ON SCHEMA jkc_modules TO :"target_role";
    GRANT SELECT,INSERT,UPDATE,DELETE ON jkc_modules.formula_group,jkc_modules.formula,jkc_modules.alert
        TO :"target_role";
    GRANT SELECT ON jkc_modules.alert_event TO :"target_role";
    GRANT SELECT(id,action,result,created_at),INSERT(actor_id,action,result)
        ON jkc_modules.admin_audit TO :"target_role";
    \if :evaluate
        GRANT INSERT(rule_id,user_id,version,batch_id,code,price_date,source_kind,source_time)
            ON jkc_modules.alert_event TO :"target_role";
    \endif
\endif
COMMIT;
