-- Optional read boundary for the v2 worker. Install as the DDL owner after
-- ingest/schema.sql and ingest/worker.sql, before granting service access.
-- The market role never needs the cutover packet, task bodies or event logs.
BEGIN;
SET LOCAL search_path=pg_catalog;
SET LOCAL lock_timeout='500ms';
SET LOCAL statement_timeout='3s';
CREATE OR REPLACE VIEW public.jkc_market_release WITH (security_barrier=true) AS
SELECT b.day,b.phase,b.batch_id,b.generated_at,b.payload,b.meta,c.packet_sha256
FROM (
    SELECT q.day,q.phase,q.batch_id,q.generated_at,q.published_at,q.quotes AS payload,
           q.meta,NULL::integer AS slot
      FROM public.jkc_ingest_quote q
    UNION ALL
    SELECT e.day,'estimate',e.batch_id,e.generated_at,NULL,e.data,e.meta,e.slot
      FROM public.jkc_ingest_estimate e
) b
JOIN public.jkc_ingest_job j
    ON j.id=CASE WHEN b.batch_id ~ '^jkc-[1-9][0-9]{0,17}-[1-9][0-9]?$'
                 THEN split_part(b.batch_id,'-',2)::bigint END
   AND j.day=b.day AND b.batch_id='jkc-'||j.id||'-'||j.attempt
JOIN public.jkc_ingest_attempt a ON a.job_id=j.id AND a.attempt=j.attempt
JOIN public.jkc_ingest_cutover c ON c.singleton AND c.cutover_day<=b.day
WHERE (SELECT count(*) FROM public.jkc_ingest_cutover)=1
  AND c.packet_sha256 ~ '^[0-9a-f]{64}$' AND c.legacy_log_id>=0
  AND c.stopped_at<=c.checked_at AND c.checked_at<=c.imported_at
  AND c.imported_at<c.expires_at AND c.expires_at<=c.stopped_at+interval '5 minutes'
  AND (c.stopped_at AT TIME ZONE 'Asia/Shanghai')::date=c.cutover_day
  AND (c.expires_at AT TIME ZONE 'Asia/Shanghai')::date=c.cutover_day
  AND c.imported_at<=current_timestamp
  -- The approval expires only for first activation. Later days use the same
  -- immutable receipt. Workers use whole seconds, PG publication has fractions.
  AND a.started_at>=date_trunc('second',c.imported_at)
  AND j.result->'cutover_sha256'=to_jsonb(c.packet_sha256)
  AND jsonb_typeof(j.result->'writer_epoch')='string'
  AND j.result->>'writer_epoch' ~ '^[1-9][0-9]{0,18}$'
  AND NOT (j.result ? 'reused')
  AND j.attempt>0 AND j.attempt<=j.budget AND j.lease_until IS NULL
  AND j.state IN ('complete','partial') AND j.state=a.state AND j.result=a.result
  AND a.finished_at=j.updated_at AND a.finished_at<j.deadline AND a.finished_at<=current_timestamp
  AND j.due_at<=a.started_at AND a.started_at<=b.generated_at AND b.generated_at<=a.finished_at
  AND j.slot%300=0 AND (j.slot BETWEEN 33900 AND 41400 OR j.slot>=46800)
  AND j.due_at >= (j.day::timestamp AT TIME ZONE 'Asia/Shanghai') +
      (j.slot + CASE WHEN j.kind<>'realtime' THEN 0 WHEN j.slot=34200 THEN 5
                    WHEN j.slot IN (46800,54000) THEN 20 ELSE 0 END)*interval '1 second'
  AND j.deadline = (j.day::timestamp AT TIME ZONE 'Asia/Shanghai') +
      (j.slot + CASE WHEN j.kind='realtime' AND j.slot IN (41400,54600) THEN 60
                     ELSE 300 END)*interval '1 second'
  AND j.result->>'batch_id'=b.batch_id AND j.result->'count'=b.meta->'count'
  AND jsonb_typeof(j.result->'published')='number'
  AND j.result->'published'=b.meta->'count' AND b.payload<>'{}'::jsonb
  AND b.meta->>'batch_id'=b.batch_id AND b.meta->>'trade_date'=b.day::text
  AND (
    (j.kind='realtime' AND j.slot BETWEEN 34200 AND 54600
     AND b.phase=CASE WHEN j.slot<54000 THEN 'intraday' ELSE 'closing' END
     AND b.published_at>=c.imported_at AND b.generated_at<=b.published_at
     AND b.published_at<a.finished_at+interval '1 second' AND b.published_at<=current_timestamp
     AND j.result-'published'-'writer_epoch'-'cutover_sha256'=b.meta)
    OR
    (j.kind IN ('estimate','save_estimate') AND b.phase='estimate' AND j.state='complete'
     AND j.slot=b.slot AND j.slot<82800 AND (j.kind='estimate' OR j.slot=57600)
     AND b.meta->'all_confirmed'='false'::jsonb
     AND b.meta->>'source_version'='holdings-qt-v1' AND b.meta->>'unit'='CNY/percent')
  );
REVOKE ALL ON public.jkc_market_release FROM PUBLIC;
COMMIT;
