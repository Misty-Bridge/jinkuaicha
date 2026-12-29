-- Single transaction, explicit direction and SHA-256 table fingerprint required.
-- Default execution without transaction-local jkc.* parameters aborts before locking.
-- No global GUC, table data, index, grants or durability changes.
DO $jkc$
DECLARE
    direction text := current_setting('jkc.estimate_action', true);
    expected text := current_setting('jkc.estimate_table', true);
    target regclass := 'public.fund_est_nav'::regclass;
    actual text;
    base numeric;
    forced numeric;
    enabled boolean;
    threshold integer;
    estimate bigint;
    delta bigint;
BEGIN
    IF direction IS NULL OR direction NOT IN ('tighten','restore') OR expected IS NULL
       OR expected !~ '^[0-9a-f]{64}$' OR pg_is_in_recovery()
       OR current_setting('transaction_read_only')::boolean
       OR current_setting('server_version_num')::integer / 10000 <> 14
       OR current_setting('lock_timeout')::interval NOT BETWEEN interval '1ms' AND interval '120ms'
       OR current_setting('statement_timeout')::interval NOT BETWEEN interval '1ms' AND interval '1800ms'
       OR current_setting('idle_in_transaction_session_timeout')::interval NOT BETWEEN interval '1ms' AND interval '4s'
       OR NOT current_setting('synchronous_commit')::boolean THEN
        RAISE EXCEPTION 'estimate operation precondition';
    END IF;
    LOCK TABLE ONLY public.fund_est_nav IN SHARE UPDATE EXCLUSIVE MODE NOWAIT;
    SELECT encode(sha256(convert_to(concat_ws('|', current_database(),
                 c.oid,c.relfilenode,c.relowner,c.relnamespace,c.relname), 'UTF8')), 'hex'),
           c.reltuples::bigint, s.n_mod_since_analyze,
           (SELECT option_value::numeric FROM pg_options_to_table(reloptions)
              WHERE option_name='autovacuum_analyze_scale_factor'),
           (SELECT option_value::boolean FROM pg_options_to_table(reloptions)
              WHERE option_name='autovacuum_enabled'),
           (SELECT option_value::integer FROM pg_options_to_table(reloptions)
              WHERE option_name='autovacuum_analyze_threshold')
    INTO STRICT actual, estimate, delta, forced, enabled, threshold
    FROM pg_class c JOIN pg_stat_user_tables s ON s.relid=c.oid
    WHERE c.oid=target AND c.relkind='r' AND c.relpersistence='p' AND NOT c.relispartition
      AND pg_has_role(c.relowner,'USAGE') AND NOT EXISTS
        (SELECT FROM pg_inherits WHERE inhparent=c.oid OR inhrelid=c.oid);
    SELECT current_setting('autovacuum_analyze_scale_factor')::numeric INTO base;
    IF expected IS DISTINCT FROM actual OR base<>0.05 OR EXISTS
        (SELECT FROM pg_locks WHERE database=(SELECT oid FROM pg_database WHERE datname=current_database())
            AND relation=target AND pid IS DISTINCT FROM pg_backend_pid()
            AND (NOT granted OR mode<>'AccessShareLock')) THEN
        RAISE EXCEPTION 'estimate target changed or busy';
    END IF;
    IF direction='tighten' THEN
        IF forced IS NOT NULL OR NOT coalesce(enabled,true)
           OR NOT current_setting('autovacuum')::boolean OR NOT current_setting('track_counts')::boolean
           OR threshold IS NOT NULL OR current_setting('autovacuum_analyze_threshold')::integer<>50
           OR estimate <= 0 OR delta IS NULL OR delta <= 50 + 0.02 * estimate OR delta > 50 + base * estimate THEN
            RAISE EXCEPTION 'estimate trigger conditions changed';
        END IF;
        ALTER TABLE ONLY public.fund_est_nav SET (autovacuum_analyze_scale_factor = 0.02);
    ELSE
        IF forced IS DISTINCT FROM 0.02 THEN
            RAISE EXCEPTION 'estimate rollback baseline changed';
        END IF;
        ALTER TABLE ONLY public.fund_est_nav RESET (autovacuum_analyze_scale_factor);
    END IF;
    SELECT option_value::numeric INTO forced
    FROM pg_class c CROSS JOIN LATERAL pg_options_to_table(c.reloptions)
    WHERE c.oid=target AND option_name='autovacuum_analyze_scale_factor';
    IF (direction='tighten' AND forced IS DISTINCT FROM 0.02)
        OR (direction='restore' AND forced IS NOT NULL) THEN
        RAISE EXCEPTION 'estimate postcondition';
    END IF;
END
$jkc$;
