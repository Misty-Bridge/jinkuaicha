-- PG14+ read-only preflight. Run with lock_timeout and statement_timeout.
-- The fingerprint identifies a specific unpartitioned table and namespace in a
-- single cluster. It does not authorize applying a change by itself.
WITH target AS (
    SELECT c.oid, c.relkind, c.relpersistence, c.relispartition, c.reltuples, c.relowner,
           c.reloptions, c.relfilenode,
           encode(sha256(convert_to(concat_ws('|', current_database(),
              c.oid, c.relfilenode, c.relowner, c.relnamespace, c.relname), 'UTF8')), 'hex') fingerprint
      FROM pg_catalog.pg_class c WHERE c.oid='public.fund_est_nav'::regclass
), config AS (
    SELECT t.*,
           (SELECT option_value::numeric FROM pg_options_to_table(reloptions)
             WHERE option_name='autovacuum_analyze_scale_factor') override_factor,
           (SELECT option_value::integer FROM pg_options_to_table(reloptions)
             WHERE option_name='autovacuum_analyze_threshold') override_threshold,
           (SELECT option_value::boolean FROM pg_options_to_table(reloptions)
             WHERE option_name='autovacuum_enabled') override_enabled
    FROM target t
)
SELECT json_build_object(
    'sample',clock_timestamp(),'fingerprint',fingerprint,
    'major',current_setting('server_version_num')::integer / 10000,
    'owner_rights',pg_has_role(c.relowner,'USAGE'),
    'ordinary',relkind='r' AND relpersistence='p' AND NOT relispartition AND NOT EXISTS(
        SELECT FROM pg_inherits WHERE inhparent=c.oid OR inhrelid=c.oid),
    'primary',NOT pg_is_in_recovery(),
    'read_only',current_setting('transaction_read_only')::boolean,
    'autovacuum',current_setting('autovacuum')::boolean,
    'track_counts',current_setting('track_counts')::boolean,
    'table_enabled',coalesce(override_enabled,true),
    'worker_cap',current_setting('autovacuum_max_workers')::int,
    'naptime',current_setting('autovacuum_naptime'),
    'inherited',current_setting('autovacuum_analyze_scale_factor')::numeric,
    'override',override_factor, 'threshold',coalesce(override_threshold,current_setting('autovacuum_analyze_threshold')::int),
    'reltuples',reltuples::bigint,'live',n_live_tup,'dead',n_dead_tup,'modified',n_mod_since_analyze,
    'last_auto',last_autoanalyze,'last_manual',last_analyze,'runs',autoanalyze_count,
    'db_stats_from',d.stats_reset,'temp_bytes',d.temp_bytes,'temp_files',d.temp_files,'deadlocks',d.deadlocks,
    'connections',(SELECT count(*) FROM pg_stat_activity WHERE backend_type='client backend'),
    'max_connections',current_setting('max_connections')::integer,
    'reserved',current_setting('superuser_reserved_connections')::integer,
    'waiting',(SELECT count(*) FROM pg_locks WHERE database=d.datid AND NOT granted),
    'write_locks',(SELECT count(*) FROM pg_locks WHERE database=d.datid AND relation=c.oid
        AND pid IS DISTINCT FROM pg_backend_pid() AND mode <> 'AccessShareLock'),
    'analyzing',(SELECT count(*) FROM pg_stat_progress_analyze WHERE datid=d.datid AND relid=c.oid),
    'vacuuming',(SELECT count(*) FROM pg_stat_progress_vacuum WHERE datid=d.datid AND relid=c.oid)
) AS profile FROM config c JOIN pg_stat_user_tables s ON s.relid=c.oid
JOIN pg_stat_database d ON d.datname=current_database();
