-- Start the transaction and COPY immutable, independently pinned JSON envelopes
-- into pg_temp.jkc_input before including this file. No persistent DDL or ledger
-- changes. Any difference from the reviewed after image aborts the entire day.
DO $guard$
DECLARE
    target date;
    observed jsonb;
    pre jsonb;
    post jsonb;
    expected_batch text;
    rows_to_restore int;
    recorded jsonb;
    signature text;
    legacy_digest text;
    approve int;
    n int;
BEGIN
    SELECT trade_day, batch, expected_changes INTO STRICT target, expected_batch, approve
      FROM pg_temp.jkc_request;
    SELECT convert_from(decode(encoded,'base64'),'UTF8')::jsonb INTO STRICT pre
      FROM pg_temp.jkc_input WHERE label='before';
    SELECT convert_from(decode(encoded,'base64'),'UTF8')::jsonb INTO STRICT post
      FROM pg_temp.jkc_input WHERE label='after';
    IF (SELECT count(*) FROM pg_temp.jkc_input)<>2 OR target>=(current_timestamp AT TIME ZONE 'Asia/Shanghai')::date OR approve<1
       OR NOT pg_try_advisory_xact_lock(1246446371,target-date '2000-01-01') THEN
        RAISE EXCEPTION 'daily image guard failed';
    END IF;
    LOCK TABLE public.jkc_archive_authority IN SHARE MODE NOWAIT;
    IF EXISTS (SELECT FROM public.jkc_archive_authority WHERE target BETWEEN first_day AND last_day)
       OR EXISTS (SELECT FROM public.archive_daily WHERE trade_date=target AND state IN ('running','queued'))
       OR NOT EXISTS (SELECT FROM public.trade_calendar WHERE trade_date=target AND is_trading) THEN
        RAISE EXCEPTION 'writer still enabled';
    END IF;
    SELECT receipt INTO STRICT recorded FROM public.jkc_archive_revision
      WHERE trade_date=target ORDER BY revision DESC LIMIT 1;
    IF recorded->>'batch_id' IS DISTINCT FROM expected_batch
       OR recorded->>'trade_date' IS DISTINCT FROM target::text
       OR recorded->>'verified' IS DISTINCT FROM 'true'
       OR recorded->>'state' NOT IN ('complete','partial') THEN
        RAISE EXCEPTION 'latest receipt differs';
    END IF;
    SELECT encode(sha256(convert_to(concat_ws('|', current_database(),
                  c.oid,c.relfilenode,c.relnamespace,c.relname,c.relowner,
                  (SELECT string_agg(concat_ws(':',attnum,attname,atttypid,atttypmod,
                                  attnotnull,attgenerated,attidentity),',' ORDER BY attnum)
                   FROM pg_attribute WHERE attrelid=c.oid AND attnum>0 AND NOT attisdropped)),
                  'UTF8')), 'hex') INTO STRICT signature
    FROM pg_class c
    WHERE c.oid='public.fund_daily'::regclass AND relkind='r' AND relpersistence='p'
      AND NOT relispartition AND NOT relrowsecurity
      AND NOT EXISTS (SELECT FROM pg_trigger WHERE tgrelid=c.oid AND NOT tgisinternal)
      AND NOT EXISTS (SELECT FROM pg_constraint WHERE confrelid=c.oid AND contype='f')
      AND NOT EXISTS (SELECT FROM pg_inherits WHERE inhparent=c.oid OR inhrelid=c.oid);
    SELECT encode(sha256(convert_to(coalesce((SELECT to_jsonb(a)::text FROM public.archive_daily a
               WHERE trade_date=target),'{}'),'UTF8')), 'hex') INTO legacy_digest;
    IF EXISTS (
        SELECT FROM (VALUES(pre),(post)) s(doc)
        WHERE doc->>'version' IS DISTINCT FROM '1' OR doc->>'day' IS DISTINCT FROM target::text
           OR doc->>'database_table' IS DISTINCT FROM signature OR doc->>'legacy_hash' IS DISTINCT FROM legacy_digest
           OR jsonb_typeof(doc->'rows') IS DISTINCT FROM 'array'
           OR jsonb_array_length(doc->'rows') NOT BETWEEN 1 AND 10000
           OR (doc->>'count')::int IS DISTINCT FROM jsonb_array_length(doc->'rows')
           OR doc->>'data_sha256' IS DISTINCT FROM encode(sha256(convert_to((doc->'rows')::text,'UTF8')),'hex')
       ) THEN RAISE EXCEPTION 'unverified daily image'; END IF;
    -- Same-date rows only, locked NOWAIT. The revision owner and the old
    -- scheduler must already be quiesced. New rows from another day are exempt.
    PERFORM code FROM public.fund_daily WHERE trade_date=target ORDER BY code FOR UPDATE NOWAIT;
    SELECT jsonb_agg(to_jsonb(t) ORDER BY code) INTO observed
      FROM public.fund_daily t WHERE trade_date=target;
    IF observed IS DISTINCT FROM post->'rows' THEN RAISE EXCEPTION 'after image changed'; END IF;

    CREATE TEMPORARY TABLE jkc_delta ON COMMIT DROP AS
        SELECT coalesce(a.row->>'code',b.row->>'code') code, b.row prior, a.row latest
        FROM jsonb_array_elements(pre->'rows') AS b(row)
        FULL JOIN jsonb_array_elements(post->'rows') AS a(row) ON b.row->>'code'=a.row->>'code'
        WHERE a.row IS DISTINCT FROM b.row;
    SELECT count(*) INTO rows_to_restore FROM pg_temp.jkc_delta;
    IF rows_to_restore<>approve OR rows_to_restore<>(SELECT count(DISTINCT code) FROM pg_temp.jkc_delta)
       OR EXISTS (
         SELECT FROM pg_temp.jkc_delta d WHERE latest IS NULL OR code !~ '^[0-9]{6}$'
           OR NOT coalesce((recorded->'codes') ? code,false)
           OR latest->>'trade_date' IS DISTINCT FROM target::text
           OR latest->>'fetch_batch_id' IS DISTINCT FROM expected_batch
           OR (prior IS NOT NULL AND
                (prior - ARRAY['close','volume','amount','nav','nav_date','nav_source','nav_type',
                     'premium_rate','data_source','suspension_status','fetch_batch_id','updated_at']) IS DISTINCT FROM
                (latest - ARRAY['close','volume','amount','nav','nav_date','nav_source','nav_type',
                     'premium_rate','data_source','suspension_status','fetch_batch_id','updated_at']))
       ) THEN RAISE EXCEPTION 'delta not owned by this batch'; END IF;

    DELETE FROM public.fund_daily t USING pg_temp.jkc_delta d
      WHERE t.trade_date=target AND t.code=d.code AND d.prior IS NULL AND to_jsonb(t)=d.latest;
    GET DIAGNOSTICS n=ROW_COUNT;
    rows_to_restore:=rows_to_restore-n;
    UPDATE public.fund_daily t
      SET close=r.close, volume=r.volume, amount=r.amount, nav=r.nav, nav_date=r.nav_date,
          nav_source=r.nav_source, nav_type=r.nav_type, premium_rate=r.premium_rate,
          data_source=r.data_source, suspension_status=r.suspension_status,
          fetch_batch_id=r.fetch_batch_id, updated_at=r.updated_at
      FROM pg_temp.jkc_delta d
      CROSS JOIN LATERAL jsonb_populate_record(NULL::public.fund_daily,d.prior) r
      WHERE d.prior IS NOT NULL AND t.trade_date=target AND t.code=d.code AND to_jsonb(t)=d.latest;
    GET DIAGNOSTICS n=ROW_COUNT;
    SELECT jsonb_agg(to_jsonb(t) ORDER BY code) INTO observed
      FROM public.fund_daily t WHERE trade_date=target;
    IF n<>rows_to_restore OR observed IS DISTINCT FROM pre->'rows' THEN
        RAISE EXCEPTION 'restored image differs';
    END IF;
END;
$guard$;
COMMIT;
