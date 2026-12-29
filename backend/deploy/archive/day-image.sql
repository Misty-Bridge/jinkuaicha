-- psql input. Private file created by day-image.sh. This is a bounded, daily
-- before/after image, not authority to change the live relation or ledger.
\set ON_ERROR_STOP on
BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;
SET LOCAL search_path = pg_catalog;
SET LOCAL DateStyle = 'ISO, YMD';
SET LOCAL TIME ZONE 'UTC';
SET LOCAL statement_timeout = '1800ms';
SET LOCAL lock_timeout = '120ms';
SET LOCAL idle_in_transaction_session_timeout = '4s';
SET LOCAL max_parallel_workers_per_gather = 0;
SET LOCAL row_security = off;
WITH identity AS (
    SELECT encode(sha256(convert_to(concat_ws('|', current_database(),
                  c.oid,c.relfilenode,c.relnamespace,c.relname,c.relowner,
                  (SELECT string_agg(concat_ws(':',attnum,attname,atttypid,atttypmod,
                                  attnotnull,attgenerated,attidentity),',' ORDER BY attnum)
                   FROM pg_attribute WHERE attrelid=c.oid AND attnum>0 AND NOT attisdropped)),
                  'UTF8')), 'hex') AS signature
    FROM pg_class c
    WHERE c.oid='public.fund_daily'::regclass AND relkind='r' AND relpersistence='p'
      AND NOT relispartition AND NOT relrowsecurity
      AND NOT EXISTS (SELECT FROM pg_trigger WHERE tgrelid=c.oid AND NOT tgisinternal)
      AND NOT EXISTS (SELECT FROM pg_constraint WHERE confrelid=c.oid AND contype='f')
      AND NOT EXISTS (SELECT FROM pg_inherits WHERE inhparent=c.oid OR inhrelid=c.oid)
), records AS (
    SELECT coalesce(jsonb_agg(to_jsonb(t) ORDER BY t.code),'[]'::jsonb) data
    FROM (SELECT * FROM public.fund_daily
          WHERE trade_date=:'day'::date ORDER BY code LIMIT 10001) t
), legacy AS (
    SELECT encode(sha256(convert_to(coalesce((SELECT to_jsonb(a)::text FROM public.archive_daily a
               WHERE trade_date=:'day'::date),'{}'),'UTF8')), 'hex') AS digest
)
SELECT jsonb_build_object('version',1,'day',:'day'::date,'database_table',signature,
       'legacy_hash',digest,'rows',data,'count',jsonb_array_length(data),
       'data_sha256',encode(sha256(convert_to(data::text,'UTF8')),'hex'))::text
FROM identity,records,legacy
WHERE :'day'::date<(current_timestamp AT TIME ZONE 'Asia/Shanghai')::date AND left(:'day',4)::int BETWEEN 2000 AND 2100
  AND EXISTS (SELECT 1 FROM public.trade_calendar WHERE trade_date=:'day'::date AND is_trading)
  AND jsonb_array_length(data) BETWEEN 1 AND 10000
  AND NOT EXISTS (SELECT FROM public.archive_daily WHERE trade_date=:'day'::date AND state IN ('queued','running'))
  AND NOT EXISTS (SELECT FROM jsonb_array_elements(data) item WHERE item->>'code' !~ '^[0-9]{6}$');
COMMIT;
