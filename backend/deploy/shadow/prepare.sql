-- Run in the intended market database only. Never change public or existing ACLs.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
SET LOCAL search_path=pg_catalog;
DO $guard$
BEGIN
  IF current_setting('server_version_num')::int/10000<>14 OR
     to_regclass('public.fund_daily') IS NULL OR
     to_regclass('public.trade_calendar') IS NULL OR
     to_regnamespace('jkc_identity') IS NOT NULL OR
     has_schema_privilege('public','public','CREATE') OR
     EXISTS(SELECT FROM pg_roles WHERE rolname='jkc_b1_shadow') THEN
    RAISE EXCEPTION 'shadow prerequisites not met';
  END IF;
END $guard$;
-- A pre-existing release projection must match the PG14 definition of
-- storage/market-release.sql under the fixed pg_catalog search path.
PREPARE jkc_shadow_view_check AS
SELECT (to_regclass('public.jkc_calendar_release') IS NULL OR EXISTS (
       SELECT FROM pg_class c WHERE c.oid=to_regclass('public.jkc_calendar_release')
         AND c.relkind='r' AND c.relpersistence='p' AND NOT c.relispartition
         AND NOT c.relrowsecurity AND NOT c.relhasrules AND NOT c.relhassubclass
         AND NOT has_any_column_privilege('public',c.oid,'SELECT,INSERT,UPDATE,REFERENCES')
         AND NOT has_table_privilege('public',c.oid,'DELETE,TRUNCATE,TRIGGER')
         AND (SELECT array_agg(attname::text ORDER BY attnum) FROM pg_attribute
                WHERE attrelid=c.oid AND attnum>0 AND NOT attisdropped)
             =ARRAY['trade_year','version','manifest','sse_body','szse_body','installed_at']
         AND (SELECT array_agg(atttypid::regtype ORDER BY attnum) FROM pg_attribute
                WHERE attrelid=c.oid AND attnum>0 AND NOT attisdropped AND attnotnull)
             =ARRAY['int4','text','jsonb','bytea','bytea','timestamptz']::regtype[]
         AND EXISTS(SELECT FROM pg_index WHERE indrelid=c.oid AND indisprimary AND
               indisvalid AND indisready AND indislive AND indnkeyatts=1 AND indkey[0]=1)
       )) AND (to_regclass('public.jkc_market_release') IS NULL OR EXISTS (
       SELECT FROM pg_class v WHERE v.oid=to_regclass('public.jkc_market_release')
         AND v.relkind='v' AND v.relpersistence='p'
         AND v.reloptions=ARRAY['security_barrier=true']::text[]
         AND NOT has_any_column_privilege('public',v.oid,'SELECT,INSERT,UPDATE,REFERENCES')
         AND NOT has_table_privilege('public',v.oid,'DELETE,TRUNCATE,TRIGGER')
         AND (SELECT array_agg(attname::text ORDER BY attnum) FROM pg_attribute
                WHERE attrelid=v.oid AND attnum>0 AND NOT attisdropped)
               =ARRAY['day','phase','batch_id','generated_at','payload','meta','packet_sha256']
         AND (SELECT array_agg(atttypid::regtype ORDER BY attnum) FROM pg_attribute
                WHERE attrelid=v.oid AND attnum>0 AND NOT attisdropped)
               =ARRAY['date','text','text','timestamptz','jsonb','jsonb','text']::regtype[]
         AND encode(sha256(convert_to(pg_get_viewdef(v.oid,false),'UTF8')),'hex')=
             'd55b2399479b51ab28b79e8276b4d2c2a7b9db1f8b973f7aa626f14d32b65ece'
       )) AS allowed_view;
EXECUTE jkc_shadow_view_check \gset
\if :allowed_view
\else
    SELECT 1/0 AS unknown_market_release_view;
\endif
CREATE ROLE jkc_b1_shadow NOLOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE
    NOREPLICATION NOBYPASSRLS CONNECTION LIMIT 2 PASSWORD NULL;
COMMENT ON ROLE jkc_b1_shadow IS 'jkc:market-shadow:1';
ALTER ROLE jkc_b1_shadow SET default_transaction_read_only=on;
ALTER ROLE jkc_b1_shadow SET statement_timeout='1800ms';
ALTER ROLE jkc_b1_shadow SET idle_in_transaction_session_timeout='4s';
ALTER ROLE jkc_b1_shadow SET lock_timeout='120ms';
ALTER ROLE jkc_b1_shadow SET max_parallel_workers_per_gather=0;
ALTER ROLE jkc_b1_shadow SET work_mem='2MB';
ALTER ROLE jkc_b1_shadow SET search_path='pg_catalog',public;
SELECT format('GRANT CONNECT ON DATABASE %I TO jkc_b1_shadow',current_database()) \gexec
COMMIT;
-- service-grants.sql has a transaction of its own. The role stays NOLOGIN
-- after any failure until the separately reviewed release gate below.
\set target_role jkc_b1_shadow
\set profile market
\ir service-grants.sql
BEGIN;
SET LOCAL lock_timeout='120ms';
SET LOCAL statement_timeout='1800ms';
SET LOCAL search_path=pg_catalog;
-- Recheck after the grant transaction, before ever enabling the role.
EXECUTE jkc_shadow_view_check \gset
\if :allowed_view
\else
    SELECT 1/0 AS unknown_market_release_view;
\endif
DEALLOCATE jkc_shadow_view_check;
DO $guard$
BEGIN
  IF (SELECT count(*) FROM pg_roles WHERE rolname='jkc_b1_shadow'
        AND NOT rolcanlogin AND NOT rolsuper AND NOT rolcreaterole AND NOT rolcreatedb
        AND NOT rolreplication AND NOT rolbypassrls AND NOT rolinherit AND rolconnlimit=2
        AND shobj_description(oid,'pg_authid')='jkc:market-shadow:1')<>1
     OR EXISTS(SELECT FROM pg_class c JOIN pg_namespace n ON c.relnamespace=n.oid
        WHERE n.nspname='public' AND c.relkind IN ('r','p','v','m','f') AND
           (has_any_column_privilege('jkc_b1_shadow',c.oid,'INSERT,UPDATE') OR
            has_table_privilege('jkc_b1_shadow',c.oid,'DELETE,TRUNCATE,TRIGGER') OR
            (has_any_column_privilege('jkc_b1_shadow',c.oid,'SELECT') AND c.relname NOT IN
            ('fund_info','fund_category','fund_fee','fund_daily','trade_calendar','jkc_market_release','jkc_calendar_release',
             'fund_holdings','fund_est_nav','asset_master','asset_daily','fund_asset_map'))))
     OR EXISTS(SELECT FROM pg_class c WHERE c.oid=to_regclass('public.jkc_market_release')
               AND NOT has_table_privilege('jkc_b1_shadow',c.oid,'SELECT'))
     -- Calendar bodies are never part of a market reader's privilege set.
     OR EXISTS(SELECT FROM pg_class c WHERE c.oid=to_regclass('public.jkc_calendar_release')
              AND (has_table_privilege('jkc_b1_shadow',c.oid,'SELECT')
                OR EXISTS(SELECT FROM pg_attribute a WHERE a.attrelid=c.oid AND a.attnum>0
                    AND NOT a.attisdropped AND (has_column_privilege('jkc_b1_shadow',c.oid,a.attnum,'SELECT')
                        IS DISTINCT FROM (a.attname IN ('trade_year','version','manifest'))))))
     OR NOT has_column_privilege('jkc_b1_shadow','public.fund_daily','fetch_batch_id','SELECT')
     OR has_schema_privilege('jkc_b1_shadow','public','CREATE') THEN
       RAISE EXCEPTION 'unexpected shadow privileges';
  END IF;
END $guard$;
ALTER ROLE jkc_b1_shadow LOGIN;
COMMIT;
