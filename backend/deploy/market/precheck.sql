-- Separate approval required to provision a role. This audit always runs read-only.
-- A successful audit covers grants and job state only. It never arms a writer.
\set ON_ERROR_STOP on
BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
SET LOCAL idle_in_transaction_session_timeout='4000ms';
SET LOCAL max_parallel_workers_per_gather=0;
SET LOCAL search_path=pg_catalog;
SET LOCAL jit=off;
DO $check$
DECLARE
  who oid;
  issues integer;
BEGIN
  SELECT oid INTO who FROM pg_roles
    WHERE rolname='jkc_market_worker' AND NOT rolsuper AND NOT rolcreatedb
      AND NOT rolcreaterole AND NOT rolbypassrls AND NOT rolinherit AND NOT rolreplication
      AND rolconnlimit=2 AND shobj_description(oid,'pg_authid')='jkc:market-ingest:market-only:1'
      AND rolconfig @> ARRAY['default_transaction_read_only=on','statement_timeout=1800ms',
                             'lock_timeout=120ms','idle_in_transaction_session_timeout=4000ms'];
  IF who IS NULL OR inet_client_addr() IS NOT NULL OR current_setting('server_version_num')::int/10000<>14
    OR to_regnamespace('jkc_identity') IS NOT NULL OR pg_is_in_recovery()
    OR EXISTS(SELECT FROM pg_auth_members m WHERE m.member=who OR m.roleid=who)
    OR EXISTS(SELECT FROM pg_database WHERE datname=current_database() AND datdba=who)
    OR has_database_privilege(who,current_database(),'CREATE')
    OR NOT has_database_privilege(who,current_database(),'CONNECT')
    OR EXISTS(SELECT FROM pg_namespace n WHERE n.nspname NOT LIKE 'pg\_%'
        AND (n.nspowner=who OR has_schema_privilege(who,n.oid,'CREATE')))
    OR EXISTS(SELECT FROM pg_db_role_setting s JOIN pg_database d ON d.oid=s.setdatabase
        WHERE s.setrole=who AND d.datname=current_database())
  THEN RAISE EXCEPTION 'worker identity or connection scope'; END IF;
  WITH base_expect(rel,ins,upd,sel) AS (VALUES
    ('trade_calendar',false,'','*'),
    ('archive_daily',false,'','trade_date state expected saved receipt updated_at'),
    ('job_log',false,'','id job_name started_at finished_at status detail'),
    ('jkc_archive_authority',false,'','*'),
    ('jkc_archive_revision',false,'','*'),
    ('fund_category',true,'','*'),
    ('fund_info',true,'name updated_at redeem_days','*'),
    ('fund_fee',true,'purchase_fee_rate redemption_fee_rate purchase_limit purchase_status redeem_status fetched_at','*'),
    ('fund_holdings',true,'quarter report_date holdings updated_at','*'),
    ('fund_daily',true,'open close high low volume amount nav nav_date nav_type nav_source data_source premium_rate suspension_status fetch_batch_id updated_at','*'),
    ('fund_asset_map',true,'weight','*'),
    ('asset_master',true,'name asset_type market updated_at','*'),
    ('asset_daily',true,'','*'),
    ('fund_est_nav',true,'','*'),
    ('jkc_ingest_job',true,'due_at deadline budget state result attempt lease_until updated_at','*'),
    ('jkc_ingest_attempt',true,'state result finished_at','*'),
    ('jkc_ingest_recheck',true,'claimed_at detected_at','*'),
    ('jkc_ingest_issue',true,'reason attempts resolved_at updated_at','*'),
    ('jkc_ingest_fact',true,'available_at','*'),
    ('jkc_ingest_info',true,'basic fee holdings attempts source_hash updated_at','*'),
    ('jkc_ingest_listing',true,'inception_date listed_on listing_source observed_at','*'),
    ('jkc_ingest_addition',true,'','*'),
    ('jkc_ingest_roster',true,'','*'),
    ('jkc_ingest_probe',true,'used','*'),
    ('jkc_ingest_quote',true,'batch_id generated_at quotes meta published_at','*'),
    ('jkc_ingest_nav_order',true,'nav observed_at batch_id schedule_epoch purchase_status redeem_status nav_change_pct sha256','*'),
    ('jkc_ingest_observation',true,'available_at','*'),
    ('jkc_ingest_original',true,'','*'),
    ('jkc_ingest_zero',true,'','*'),
    ('jkc_ingest_adjusted',true,'','*'),
    ('jkc_ingest_adjusted_check',true,'','*'),
    ('jkc_ingest_estimate',true,'slot batch_id generated_at data meta','*'),
    ('jkc_ingest_est_slot',true,'','*'),
    ('jkc_ingest_pause',true,'until_at observed_at','*')
  ), expect AS (
    SELECT * FROM base_expect
    UNION ALL
    SELECT 'jkc_ingest_cutover',true,'','*'
      WHERE to_regclass('public.jkc_ingest_cutover') IS NOT NULL
  ), relations AS (
    SELECT c.oid,c.relname,c.relkind,c.relowner,c.relrowsecurity,n.nspname,
        e.rel,e.ins,string_to_array(e.upd,' ') AS upd,e.sel
    FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace
      LEFT JOIN expect e ON n.nspname='public' AND e.rel=c.relname
    WHERE c.relkind IN ('r','p','m','f','v') AND n.nspname NOT LIKE 'pg\_%'
        AND n.nspname<>'information_schema'
  ), invalid AS (
    SELECT 1 FROM expect e WHERE NOT EXISTS(SELECT FROM relations r WHERE r.rel=e.rel)
    UNION ALL
    SELECT 1 FROM relations r WHERE
        r.relowner=who OR (r.rel IS NOT NULL AND (r.relkind NOT IN ('r','p') OR r.relrowsecurity))
        OR has_table_privilege(who,r.oid,'UPDATE,TRUNCATE,TRIGGER,REFERENCES')
        OR has_any_column_privilege(who,r.oid,'REFERENCES')
        OR has_table_privilege(who,r.oid,'SELECT') IS DISTINCT FROM coalesce(r.sel='*',false)
        OR has_table_privilege(who,r.oid,'INSERT') IS DISTINCT FROM coalesce(r.ins,false)
        OR has_table_privilege(who,r.oid,'DELETE') IS DISTINCT FROM coalesce(r.rel='fund_asset_map',false)
        OR EXISTS(SELECT FROM pg_attribute a WHERE a.attrelid=r.oid AND a.attnum>0 AND NOT a.attisdropped
           AND (has_column_privilege(who,r.oid,a.attnum,'UPDATE') IS DISTINCT FROM
                    coalesce(a.attname::text=ANY(r.upd),false)
                OR has_column_privilege(who,r.oid,a.attnum,'INSERT') IS DISTINCT FROM coalesce(r.ins,false)
                OR has_column_privilege(who,r.oid,a.attnum,'SELECT') IS DISTINCT FROM
                    coalesce(r.sel='*' OR a.attname::text=ANY(string_to_array(r.sel,' ')),false)))
        OR EXISTS(SELECT FROM unnest(r.upd || CASE WHEN r.sel='*' THEN '{}'::text[] ELSE string_to_array(r.sel,' ') END) u
            WHERE NOT EXISTS(SELECT FROM pg_attribute a WHERE a.attrelid=r.oid AND a.attnum>0
                             AND NOT a.attisdropped AND a.attname=u))
    UNION ALL
    SELECT 1 FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace
      WHERE c.relkind='S' AND n.nspname NOT LIKE 'pg\_%' AND n.nspname<>'information_schema'
        AND (c.relowner=who OR has_sequence_privilege(who,c.oid,'SELECT,USAGE,UPDATE'))
  ) SELECT count(*) INTO issues FROM invalid;
  IF issues<>0 THEN RAISE EXCEPTION 'market access matrix mismatch'; END IF;
END $check$;
SELECT json_build_object(
  'cutover_present',to_regclass('public.jkc_ingest_cutover') IS NOT NULL,
  'scope','market-only','read_only',current_setting('transaction_read_only')='on',
  'temp_inherited',has_database_privilege('jkc_market_worker',current_database(),'TEMP'),
  'login',(SELECT rolcanlogin FROM pg_roles WHERE rolname='jkc_market_worker'),
  'role_sessions',(SELECT count(*) FROM pg_stat_activity WHERE datname=current_database() AND usename='jkc_market_worker'),
  'revision_write',has_any_column_privilege('jkc_market_worker','public.jkc_archive_revision','INSERT,UPDATE'),
  'legacy_busy',(SELECT count(*) FROM public.archive_daily WHERE state NOT IN ('manual','complete')),
  'active_leases',(SELECT count(*) FROM public.jkc_ingest_job WHERE state='running' AND lease_until>clock_timestamp()),
  'writer_lock',EXISTS(SELECT FROM pg_locks WHERE locktype='advisory' AND granted
       AND database=(SELECT oid FROM pg_database WHERE datname=current_database())
       AND classid=1246446381 AND objid=3 AND objsubid=2),
  'lock_waits',(SELECT count(*) FROM pg_stat_activity WHERE datname=current_database() AND wait_event_type='Lock'));
COMMIT;
