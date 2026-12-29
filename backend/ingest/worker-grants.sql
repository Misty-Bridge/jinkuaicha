-- Administration only. psql -X -v ON_ERROR_STOP=1 -v worker=<dedicated_role>
-- Run after schema.sql, worker.sql and storage/archive.sql. No login creation,
-- schema changes, account access or archive authorization. Not for the standalone CLI.
BEGIN;
SET LOCAL search_path = pg_catalog, public;
SELECT set_config('jkc.ingest_role', :'worker', true) AS checked_role \gset
DO $guard$
DECLARE
    target text := current_setting('jkc.ingest_role');
BEGIN
    IF target = current_user OR NOT EXISTS (
        SELECT FROM pg_roles WHERE rolname=target AND NOT rolsuper AND NOT rolcreatedb
            AND NOT rolcreaterole AND NOT rolreplication AND NOT rolbypassrls
    ) OR EXISTS (
        SELECT FROM pg_database d WHERE datname=current_database() AND pg_has_role(target,d.datdba,'MEMBER')
    ) OR EXISTS (
        SELECT FROM pg_class c WHERE c.relnamespace='public'::regnamespace
        AND c.relkind IN ('r','p','m','v') AND pg_has_role(target,c.relowner,'MEMBER')
    ) THEN
        RAISE EXCEPTION 'dedicated non-owner required';
    END IF;
END $guard$;
GRANT USAGE ON SCHEMA public TO :"worker";
GRANT SELECT ON trade_calendar, jkc_archive_authority TO :"worker";
GRANT SELECT(trade_date,state,expected,saved,receipt,updated_at) ON archive_daily TO :"worker";
GRANT SELECT(id,job_name,started_at,finished_at,status,detail) ON job_log TO :"worker";
\if :{?market_only}
GRANT SELECT ON jkc_archive_revision TO :"worker";
DO $limited$
BEGIN
    IF has_any_column_privilege(current_setting('jkc.ingest_role'),'jkc_archive_revision','INSERT') THEN
        RAISE EXCEPTION 'archive writer must be separately approved';
    END IF;
END $limited$;
\else
GRANT SELECT,INSERT ON jkc_archive_revision TO :"worker";
\endif

GRANT SELECT,INSERT ON fund_category, fund_info, fund_fee, fund_holdings, fund_daily,
    fund_asset_map, asset_master, asset_daily, fund_est_nav TO :"worker";
GRANT UPDATE(name,updated_at,redeem_days) ON fund_info TO :"worker";
GRANT UPDATE(purchase_fee_rate,redemption_fee_rate,purchase_limit,purchase_status,redeem_status,fetched_at)
    ON fund_fee TO :"worker";
GRANT UPDATE(quarter,report_date,holdings,updated_at) ON fund_holdings TO :"worker";
GRANT UPDATE(open,close,high,low,volume,amount,nav,nav_date,nav_type,nav_source,data_source,
    premium_rate,suspension_status,fetch_batch_id,updated_at) ON fund_daily TO :"worker";
GRANT UPDATE(name,asset_type,market,updated_at) ON asset_master TO :"worker";
GRANT UPDATE(weight),DELETE ON fund_asset_map TO :"worker";

GRANT SELECT,INSERT ON public.jkc_ingest_cutover TO :"worker";
GRANT SELECT,INSERT ON jkc_ingest_job, jkc_ingest_attempt, jkc_ingest_recheck,
    jkc_ingest_issue, jkc_ingest_fact, jkc_ingest_info, jkc_ingest_listing, jkc_ingest_addition,
    jkc_ingest_roster, jkc_ingest_probe, jkc_ingest_quote, jkc_ingest_nav_order,
    jkc_ingest_observation, jkc_ingest_original, jkc_ingest_zero, jkc_ingest_adjusted,
    jkc_ingest_adjusted_check, jkc_ingest_estimate, jkc_ingest_est_slot, jkc_ingest_pause TO :"worker";
GRANT UPDATE(until_at,observed_at) ON jkc_ingest_pause TO :"worker";
GRANT UPDATE(due_at,deadline,budget,state,result,attempt,lease_until,updated_at)
    ON jkc_ingest_job TO :"worker";
GRANT UPDATE(state,result,finished_at) ON jkc_ingest_attempt TO :"worker";
GRANT UPDATE(claimed_at,detected_at) ON jkc_ingest_recheck TO :"worker";
GRANT UPDATE(reason,attempts,resolved_at,updated_at) ON jkc_ingest_issue TO :"worker";
GRANT UPDATE(available_at) ON jkc_ingest_fact TO :"worker";
GRANT UPDATE(available_at) ON jkc_ingest_observation TO :"worker";
GRANT UPDATE(basic,fee,holdings,attempts,source_hash,updated_at) ON jkc_ingest_info TO :"worker";
GRANT UPDATE(inception_date,listed_on,listing_source,observed_at) ON jkc_ingest_listing TO :"worker";
GRANT UPDATE(used) ON jkc_ingest_probe TO :"worker";
GRANT UPDATE(batch_id,generated_at,quotes,meta,published_at) ON jkc_ingest_quote TO :"worker";
GRANT UPDATE(nav,observed_at,batch_id,schedule_epoch,purchase_status,redeem_status,nav_change_pct,sha256)
    ON jkc_ingest_nav_order TO :"worker";
GRANT UPDATE(slot,batch_id,generated_at,data,meta) ON jkc_ingest_estimate TO :"worker";

DO $guard$
DECLARE
    target text := current_setting('jkc.ingest_role');
BEGIN
    IF has_table_privilege(target,'jkc_archive_authority','INSERT, UPDATE, DELETE, TRUNCATE, TRIGGER')
       OR has_table_privilege(target,'jkc_archive_excerpt_release','INSERT, UPDATE, DELETE, TRUNCATE, TRIGGER')
       OR has_table_privilege(target,'jkc_archive_revision','UPDATE, DELETE, TRUNCATE, TRIGGER')
       OR has_table_privilege(target,'archive_daily','INSERT, UPDATE, DELETE, TRUNCATE, TRIGGER')
       OR has_table_privilege(target,to_regclass('public.archive_activation'),'DELETE, TRUNCATE, TRIGGER')
       OR has_any_column_privilege(target,to_regclass('public.archive_activation'),'INSERT, UPDATE')
       OR has_any_column_privilege(target,'jkc_archive_authority','INSERT, UPDATE')
       OR has_any_column_privilege(target,'jkc_archive_excerpt_release','INSERT, UPDATE')
       OR has_any_column_privilege(target,'jkc_archive_revision','UPDATE')
       OR has_any_column_privilege(target,'archive_daily','INSERT, UPDATE')
       OR has_any_column_privilege(target,'public.jkc_ingest_cutover','UPDATE')
       OR has_table_privilege(target,'public.jkc_ingest_cutover','DELETE, TRUNCATE, TRIGGER')
       OR has_any_column_privilege(target,'jkc_ingest_original','UPDATE')
       OR has_table_privilege(target,'jkc_ingest_original','DELETE, TRUNCATE') THEN
        RAISE EXCEPTION 'unexpected authority or revision permissions';
    END IF;
END $guard$;
COMMIT;
