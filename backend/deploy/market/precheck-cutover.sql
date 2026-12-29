-- Mandatory for a worker implementing jkc.worker.cutover.v2.
-- This entry point refuses old packages and cannot enable a writer.
\set ON_ERROR_STOP on
\ir precheck.sql
BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
SET LOCAL idle_in_transaction_session_timeout='4000ms';
SET LOCAL max_parallel_workers_per_gather=0;
SET LOCAL search_path=pg_catalog;
DO $guard$
BEGIN
  IF NOT EXISTS (
    SELECT FROM pg_class c WHERE c.oid='public.jkc_ingest_cutover'::regclass
      AND c.relkind='r' AND NOT c.relrowsecurity AND NOT c.relispartition
      AND NOT EXISTS (SELECT FROM pg_trigger WHERE tgrelid=c.oid AND NOT tgisinternal)
      AND NOT EXISTS (SELECT FROM pg_rewrite WHERE ev_class=c.oid)
      AND (SELECT array_agg(attname::text ORDER BY attnum) FROM pg_attribute WHERE
        attrelid=c.oid AND attnum>0 AND NOT attisdropped)=
        ARRAY['singleton','cutover_day','packet_sha256','plan_sha256','legacy_sha256',
        'stopped_at','checked_at','expires_at','previous_day','previous_state','slots','imported_at','legacy_log_id']
      AND (SELECT array_agg(atttypid::regtype ORDER BY attnum) FROM pg_attribute
        WHERE attrelid=c.oid AND attnum>0 AND NOT attisdropped AND attnotnull)=
        ARRAY['boolean','date','text','text','text','timestamptz','timestamptz','timestamptz',
              'date','text','jsonb','timestamptz','bigint']::regtype[]
      AND has_column_privilege('jkc_market_worker','public.job_log','finished_at','SELECT')
      AND EXISTS(SELECT FROM pg_constraint ck WHERE ck.conrelid=c.oid AND ck.contype='c'
        AND ck.convalidated AND pg_get_expr(ck.conbin,ck.conrelid)='(legacy_log_id >= 0)')
      AND EXISTS(SELECT FROM pg_index i WHERE i.indrelid=c.oid AND i.indisprimary
        AND i.indisvalid AND i.indkey[0]=1 AND i.indnkeyatts=1)
      AND has_table_privilege('jkc_market_worker',c.oid,'SELECT')
      AND has_table_privilege('jkc_market_worker',c.oid,'INSERT')
      AND NOT has_any_column_privilege('jkc_market_worker',c.oid,'UPDATE,REFERENCES')
      AND NOT has_table_privilege('jkc_market_worker',c.oid,'DELETE,TRUNCATE,TRIGGER')
      AND NOT has_any_column_privilege('public',c.oid,'SELECT,INSERT,UPDATE,REFERENCES')
      AND NOT has_table_privilege('public',c.oid,'DELETE,TRUNCATE,TRIGGER')
  ) THEN RAISE EXCEPTION 'cutover storage not ready'; END IF;
END $guard$;
SELECT json_build_object(
  'registered',(SELECT count(*) FROM public.jkc_ingest_cutover),
  'prior_jobs',EXISTS(SELECT FROM public.jkc_ingest_job),
  'unsettled_prior',EXISTS(SELECT FROM public.archive_daily WHERE state NOT IN ('manual','complete')),
  'fence_held',EXISTS(SELECT FROM pg_locks WHERE locktype='advisory'
    AND database=(SELECT oid FROM pg_database WHERE datname=current_database())
    AND classid=1246446381 AND objsubid=2 AND objid IN (3,4) AND granted)
);
COMMIT;
