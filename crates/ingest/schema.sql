CREATE TABLE IF NOT EXISTS ingest_point (
    kind text NOT NULL, code varchar(6) NOT NULL, day date NOT NULL,
    observed timestamp NOT NULL, data jsonb NOT NULL, PRIMARY KEY(kind,code,day)
);
-- The first observed schedule is the lower bound for automatic close recovery.
CREATE TABLE IF NOT EXISTS ingest_archive_start (
 scope text[] PRIMARY KEY, first_slot timestamp NOT NULL
);
CREATE TABLE IF NOT EXISTS ingest_task (
    job text NOT NULL,
    slot timestamp NOT NULL, scope text[] NOT NULL,
    completed_at timestamptz NOT NULL DEFAULT now(),
    PRIMARY KEY(job,slot,scope)
);
CREATE TABLE IF NOT EXISTS ingest_health (
 job text NOT NULL, scope text[] NOT NULL, slot timestamp NOT NULL,
 status text NOT NULL, checked_at timestamptz NOT NULL DEFAULT now(),
 PRIMARY KEY(job,scope)
);
CREATE TABLE IF NOT EXISTS ingest_failure (
 job text NOT NULL, scope text[] NOT NULL, slot timestamp NOT NULL,
 status text NOT NULL, attempts integer NOT NULL DEFAULT 1,
 updated_at timestamptz NOT NULL DEFAULT now(), resolved_at timestamptz,
 PRIMARY KEY(job,scope,slot)
);

-- No implicit backfill. Historical dates and quarter labels do not establish provenance.
CREATE TABLE IF NOT EXISTS ingest_holding_evidence (
    code varchar(6) PRIMARY KEY REFERENCES fund_holdings(code) ON DELETE CASCADE,
    source text NOT NULL CHECK (source IN ('f10_dated','official_statement')),
    quarter varchar(6) NOT NULL,
    report_date date NOT NULL,
    holdings jsonb NOT NULL CHECK (jsonb_typeof(holdings)='array' AND jsonb_array_length(holdings) BETWEEN 1 AND 10),
    revision bigint NOT NULL DEFAULT 1 CHECK (revision>0),
    verified_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    CHECK (quarter=extract(year FROM report_date)::integer::text||'Q'||extract(quarter FROM report_date)::integer::text),
    CHECK ((extract(month FROM report_date),extract(day FROM report_date)) IN ((3,31),(6,30),(9,30),(12,31)))
);

-- Read-only outcome inspection. It does not start timers or trigger refetches.
CREATE OR REPLACE VIEW ingest_watch AS
SELECT h.job,h.slot,h.status,h.checked_at,cardinality(h.scope) AS expected_count,
       visible.n AS visible_count,
       CASE WHEN h.status='running' AND h.checked_at<now()-interval '90 seconds' THEN 'stalled'
            WHEN h.status<>'ok' THEN h.status
            WHEN visible.n=0 THEN 'empty'
            WHEN visible.n<cardinality(h.scope) THEN 'partial'
            ELSE 'complete' END AS outcome
FROM ingest_health h
LEFT JOIN LATERAL (
  SELECT CASE h.job
    WHEN 'qt' THEN (SELECT count(*) FROM ingest_point p
        WHERE p.kind='qt' AND p.code=ANY(h.scope) AND p.day=h.slot::date
        AND p.observed>=h.slot-interval '360 seconds' AND p.observed<h.slot+interval '5 minutes'
        AND CASE WHEN jsonb_typeof(p.data->'price')='number' THEN (p.data->>'price')::numeric>0 ELSE false END)
    WHEN 'estimate' THEN (SELECT count(DISTINCT a.code) FROM fund_est_verified a
        JOIN fund_snapshot s ON s.code=a.code AND s.nav=a.nav
        JOIN fund_holdings f ON f.code=a.code JOIN ingest_holding_evidence e
        ON e.code=f.code AND e.report_date=f.report_date AND e.quarter=f.quarter AND e.holdings=f.holdings
        WHERE a.code=ANY(h.scope) AND a.trade_date=h.slot::date AND a.est_nav>0
        AND a.snapshot_time>=h.slot AT TIME ZONE 'Asia/Shanghai'
        AND a.snapshot_time<(h.slot+interval '5 minutes') AT TIME ZONE 'Asia/Shanghai'
        AND (a.est_nav<>a.nav OR a.est_change_pct<>0))
    WHEN 'daily_save' THEN (SELECT count(*) FROM fund_daily d WHERE d.code=ANY(h.scope)
        AND d.trade_date=h.slot::date-1 AND d.close>0 AND d.nav>0 AND d.nav_date<=d.trade_date)
    WHEN 'lsjz' THEN (SELECT count(DISTINCT p.code) FROM ingest_point p WHERE p.code=ANY(h.scope)
        AND p.kind='lsjz' AND p.observed>=h.slot AND p.observed<h.slot+interval '5 minutes' AND CASE WHEN jsonb_typeof(p.data->'nav')='number' THEN (p.data->>'nav')::numeric>0 ELSE false END)
    WHEN 'day' THEN (SELECT count(*) FROM ingest_point p WHERE p.code=ANY(h.scope)
        AND p.kind='day' AND p.day=h.slot::date AND CASE WHEN jsonb_typeof(p.data->'close')='number' THEN (p.data->>'close')::numeric>0 ELSE false END)
    END AS n
) visible ON true
WHERE h.job IN ('qt','estimate','daily_save','lsjz','day');

CREATE OR REPLACE VIEW ingest_retention_inventory AS
SELECT 'task' AS kind,count(*) AS rows,min(completed_at) AS oldest FROM ingest_task
UNION ALL SELECT 'health',count(*),min(checked_at) FROM ingest_health
UNION ALL SELECT 'open_failure',count(*),min(updated_at) FROM ingest_failure WHERE resolved_at IS NULL
UNION ALL SELECT 'resolved_failure',count(*),min(resolved_at) FROM ingest_failure WHERE resolved_at IS NOT NULL;

-- Includes the cold-start case where no worker has recorded a slot.
CREATE OR REPLACE VIEW ingest_freshness AS
SELECT c.t AS beijing_time,
       (SELECT is_trading FROM trade_calendar WHERE trade_date=c.t::date) AS trading,
       (SELECT count(*) FROM ingest_point p WHERE p.kind='qt' AND p.day=c.t::date
          AND p.observed>c.t-interval '360 seconds' AND p.observed<=c.t
          AND CASE WHEN jsonb_typeof(p.data->'price')='number' THEN (p.data->>'price')::numeric>0 ELSE false END) AS quotes,
       (SELECT count(DISTINCT a.code) FROM fund_est_verified a
          JOIN fund_snapshot s ON s.code=a.code AND s.nav=a.nav
          JOIN fund_holdings f ON f.code=a.code JOIN ingest_holding_evidence e
            ON e.code=f.code AND e.report_date=f.report_date AND e.quarter=f.quarter AND e.holdings=f.holdings
          WHERE c.t::date-f.report_date BETWEEN 0 AND 200 AND a.trade_date=c.t::date AND a.est_nav>0
            AND a.snapshot_time>now()-interval '360 seconds' AND a.snapshot_time<=now()
            AND (a.est_nav<>a.nav OR a.est_change_pct<>0)) AS estimates
FROM (SELECT now() AT TIME ZONE 'Asia/Shanghai' AS t) c;

-- One terminal event per download. No response bodies, identifiers or provider errors.
CREATE TABLE IF NOT EXISTS ingest_download (
    job text NOT NULL CHECK (job IN ('qt','day','lsjz')),
    slot timestamp NOT NULL,
    status text NOT NULL CHECK(status IN ('running','ok','cancelled','timeout','blocked','invalid','stale','transport_error','database_error','incomplete')),
    expected int NOT NULL CHECK(expected BETWEEN 1 AND 8192),
    collected int NOT NULL DEFAULT 0 CHECK(collected BETWEEN 0 AND expected),
    requests int NOT NULL DEFAULT 0 CHECK(requests>=0),
    retries int NOT NULL DEFAULT 0 CHECK(retries>=0),
    started_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    finished_at timestamptz,
    PRIMARY KEY(job,slot)
);

-- Upgrade the original bound when applying this schema to an existing worker.
ALTER TABLE ingest_download DROP CONSTRAINT IF EXISTS ingest_download_expected_check,
 ADD CONSTRAINT ingest_download_expected_check CHECK(expected BETWEEN 1 AND 8192);
CREATE OR REPLACE VIEW ingest_download_stalled AS
 SELECT job,slot,status FROM ingest_download WHERE status='blocked' OR
 (status='running' AND clock_timestamp()>=(slot AT TIME ZONE 'Asia/Shanghai')+
 CASE job WHEN 'qt' THEN interval '5 minutes' WHEN 'day' THEN interval '86 minutes' ELSE interval '56 minutes' END);
CREATE OR REPLACE VIEW ingest_failure_streak AS
WITH runs AS (
  SELECT 'download' AS origin, job, ARRAY[]::text[] AS scope, slot, status FROM ingest_download
  UNION ALL SELECT 'serve',job,scope,slot,'ok' FROM ingest_task
  UNION ALL SELECT 'serve',f.job,f.scope,f.slot,f.status FROM ingest_failure f
    WHERE resolved_at IS NULL AND NOT EXISTS(SELECT FROM ingest_task t
        WHERE t.job=f.job AND t.scope=f.scope AND t.slot=f.slot)
), recent AS (
  SELECT *,max(slot) FILTER(WHERE status='ok') OVER(PARTITION BY origin,job,scope) AS last_ok
  FROM runs
), streak AS (
  SELECT origin,job,scope,last_ok,max(slot) AS last_slot,
    count(*) FILTER(WHERE status NOT IN ('ok','running') AND (last_ok IS NULL OR slot>last_ok)) AS consecutive_failures
  FROM recent GROUP BY origin,job,scope,last_ok
)
SELECT origin,job,cardinality(scope) AS scope_size,last_ok,last_slot,consecutive_failures,
       consecutive_failures>=3 OR (origin='download' AND EXISTS(
 SELECT FROM ingest_download_stalled d WHERE d.job=streak.job)) AS needs_attention FROM streak;

CREATE OR REPLACE VIEW ingest_download_inventory AS
SELECT job,status,count(*) AS rounds,min(started_at) AS oldest,max(started_at) AS newest,
       sum(expected) AS expected,sum(collected) AS collected,sum(requests) AS requests,sum(retries) AS retries
FROM ingest_download GROUP BY job,status;


-- Combined-mode only. Never grant the identity service access to this view.
-- The newest usable quote can supersede a closing snapshot for intraday alerts.
CREATE OR REPLACE VIEW ingest_alert_snapshot AS
SELECT s.code,coalesce(p.day,s.trade_date) AS trade_date,
       coalesce(p.price,s.close) AS close,s.nav,
       CASE WHEN p.day IS NULL THEN s.premium_rate
            WHEN s.nav>0 AND s.nav<'Infinity'::numeric THEN round((p.price-s.nav)*100/s.nav,4) END AS premium_rate,
       CASE WHEN p.day IS NULL THEN s.turnover_rate ELSE (p.data->>'turnover_rate')::numeric END AS turnover_rate,
       CASE WHEN p.day IS NULL THEN s.change_pct ELSE (p.data->>'change_pct')::numeric END AS change_pct,
       CASE WHEN p.day IS NULL THEN s.amount WHEN p.data->>'estimated'='false' THEN (p.data->>'amount')::numeric END AS amount,
       CASE WHEN p.day IS NULL THEN s.volume ELSE (p.data->>'volume')::bigint END AS volume,
       d.nav_date,d.nav_type
FROM fund_snapshot s
LEFT JOIN fund_daily d ON d.code=s.code AND d.trade_date=s.trade_date AND d.nav=s.nav AND d.close=s.close
LEFT JOIN LATERAL (
 SELECT q.day,q.data,(q.data->>'price')::numeric AS price
 FROM ingest_point q JOIN trade_calendar c ON c.trade_date=q.day AND c.is_trading
 WHERE q.kind='qt' AND q.code=s.code AND q.day=(now() AT TIME ZONE 'Asia/Shanghai')::date
   AND q.observed::date=q.day AND q.observed<=now() AT TIME ZONE 'Asia/Shanghai'
   AND q.observed>(now() AT TIME ZONE 'Asia/Shanghai')-interval '360 seconds'
   AND q.data->>'suspension_status'='trading' AND (q.data->>'volume')::bigint>0
   AND (q.data->>'price')::numeric>0 AND (q.data->>'price')::numeric<'Infinity'::numeric
) p ON true;

-- Show missed daily closes after a restart without granting authority to
-- republish earlier history. A missing calendar row is never a holiday.
CREATE OR REPLACE VIEW ingest_archive_gaps AS
SELECT s.scope,c.slot,CASE WHEN t.is_trading IS NULL THEN 'calendar_missing'
 WHEN f.status IS NOT NULL THEN f.status ELSE 'missing_receipt' END AS reason
FROM ingest_archive_start s
CROSS JOIN LATERAL generate_series(
 greatest(s.first_slot::date+time '08:30',
   (now() AT TIME ZONE 'Asia/Shanghai')::date-31+time '08:30'),
 now() AT TIME ZONE 'Asia/Shanghai', interval '1 day') c(slot)
LEFT JOIN trade_calendar t ON t.trade_date=c.slot::date-1
LEFT JOIN ingest_failure f ON f.job='daily_save' AND f.scope=s.scope AND f.slot=c.slot AND f.resolved_at IS NULL
WHERE c.slot>=s.first_slot AND t.is_trading IS DISTINCT FROM false
 AND NOT EXISTS(SELECT FROM ingest_task r WHERE r.job='daily_save' AND r.slot=c.slot AND r.scope=s.scope);
