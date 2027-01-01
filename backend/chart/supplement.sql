BEGIN;
SET LOCAL search_path=pg_catalog;
SET LOCAL lock_timeout='300ms';
CREATE TABLE IF NOT EXISTS public.jkc_archive_supplement (
 trade_date date NOT NULL,
 code text NOT NULL CHECK(code ~ '^[0-9]{6}$'),
 kind text NOT NULL CHECK(kind IN ('amount','no_trade','execution')),
 archive_sha text NOT NULL CHECK(archive_sha ~ '^[0-9a-f]{64}$'),
 daily_sha text NOT NULL CHECK(daily_sha ~ '^[0-9a-f]{64}$'),
 evidence_sha text NOT NULL CHECK(evidence_sha ~ '^[0-9a-f]{64}$'),
 observation jsonb NOT NULL CHECK(jsonb_typeof(observation)='object'),
 sources jsonb NOT NULL CHECK(jsonb_typeof(sources)='array' AND jsonb_array_length(sources)>=2),
 observed_at timestamptz NOT NULL,
 recorded_at timestamptz NOT NULL DEFAULT clock_timestamp(),
 asof_eligible boolean NOT NULL DEFAULT false CHECK(NOT asof_eligible),
 PRIMARY KEY(trade_date,code,kind,evidence_sha),
 CHECK(observed_at<=recorded_at AND observed_at>=(trade_date+time '15:00') AT TIME ZONE 'Asia/Shanghai')
);
REVOKE ALL ON public.jkc_archive_supplement FROM PUBLIC;
COMMIT;
BEGIN;
SET LOCAL lock_timeout='250ms';
SET LOCAL search_path=pg_catalog;
CREATE OR REPLACE FUNCTION public.jkc_history_digest(anyelement)
RETURNS text LANGUAGE sql STABLE STRICT SECURITY INVOKER
SET search_path=pg_catalog SET timezone='Asia/Shanghai' SET datestyle='ISO,YMD'
AS $$ SELECT encode(sha256(convert_to(to_jsonb($1)::text,'UTF8')),'hex') $$;
REVOKE ALL ON FUNCTION public.jkc_history_digest(anyelement) FROM PUBLIC;
GRANT EXECUTE ON FUNCTION public.jkc_history_digest(anyelement) TO jkc_live_reader,jkc_chart_reader;
CREATE OR REPLACE VIEW public.jkc_history_supplement AS
WITH candidates AS (
 SELECT s.code,s.trade_date,s.kind,s.recorded_at,s.observed_at,
 CASE WHEN s.kind='amount' THEN (s.observation->>'amount_cny_exact')::numeric ELSE 0::numeric END amount
 FROM public.jkc_archive_supplement s
 JOIN public.fund_daily d ON d.code=s.code AND d.trade_date=s.trade_date
 JOIN public.archive_daily a ON a.trade_date=s.trade_date
 WHERE a.state='manual' AND a.receipt->'missing_codes' ? s.code AND NOT s.asof_eligible
 AND d.amount IS NULL AND d.suspension_status IS DISTINCT FROM 'suspended'
 AND public.jkc_history_digest(d)=s.daily_sha
 AND public.jkc_history_digest(a)=s.archive_sha
 AND NOT EXISTS (SELECT FROM public.jkc_archive_revision r WHERE r.trade_date=s.trade_date)
 AND ((s.kind='no_trade' AND d.close IS NULL AND d.volume IS NULL AND d.data_source IS NULL
       AND (s.observation->'volume'='0'::jsonb OR s.observation->'volume_lots'='0'::jsonb)
       AND s.observation->'amount_cny'='0'::jsonb)
   OR (s.kind='amount' AND d.close>0 AND d.volume>0 AND s.observation->>'amount_cny_exact' ~ '^[0-9]+([.][0-9]+)?$'))
)
SELECT code,trade_date,min(kind) AS kind,min(amount) AS amount,
 min(recorded_at) AS recorded_at,min(observed_at) AS observed_at
FROM candidates GROUP BY code,trade_date
HAVING count(DISTINCT (kind,amount))=1 AND (min(kind)='no_trade' OR min(amount)>0);
REVOKE ALL ON public.jkc_history_supplement FROM PUBLIC;
GRANT SELECT(code,trade_date,kind,amount,recorded_at,observed_at)
 ON public.jkc_history_supplement TO jkc_live_reader,jkc_chart_reader;
COMMIT;
SELECT jsonb_build_object('history',count(*),'amount',count(*) FILTER(WHERE kind='amount'),'no_trade',count(*) FILTER(WHERE kind='no_trade'))
 FROM public.jkc_history_supplement;
