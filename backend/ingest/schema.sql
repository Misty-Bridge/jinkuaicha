-- PostgreSQL 14+. Provision once, outside the unprivileged worker.
BEGIN;

-- A date cannot silently shrink if a category is removed before archive.
CREATE TABLE IF NOT EXISTS jkc_ingest_roster (
    day date NOT NULL,
    code text NOT NULL CHECK (code ~ '^[0-9]{6}$'),
    category text NOT NULL CHECK (category IN ('LOF','ETF')),
    first_seen timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY (day,code,category)
);

-- Current accepted generation per phase, not a collection of individually patched rows.
CREATE TABLE IF NOT EXISTS jkc_ingest_quote (
    day date NOT NULL,
    phase text NOT NULL CHECK (phase IN ('intraday','closing')),
    batch_id text NOT NULL CHECK (length(batch_id) BETWEEN 1 AND 128),
    generated_at timestamptz NOT NULL,
    quotes jsonb NOT NULL CHECK (jsonb_typeof(quotes)='object' AND quotes <> '{}'::jsonb),
    meta jsonb NOT NULL CHECK (jsonb_typeof(meta)='object'),
    published_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(day,phase),
    UNIQUE(batch_id),
    CHECK ((generated_at AT TIME ZONE 'Asia/Shanghai')::date=day),
    CHECK (meta ?& ARRAY['trade_date','batch_id','phase','generated_at','source_time','oldest_time','expected','count','tradable_active']
       AND (meta->>'trade_date')::date=day AND meta->>'batch_id'=batch_id AND meta->>'phase'=phase
       AND (meta->>'generated_at')::timestamptz=generated_at)
);

-- Only independently verified zero proofs. Failed probes live in jkc_ingest_issue.
CREATE TABLE IF NOT EXISTS jkc_ingest_zero (
    day date NOT NULL,
    code text NOT NULL CHECK (code ~ '^[0-9]{6}$'),
    batch_id text NOT NULL,
    evidence jsonb NOT NULL,
    verified_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(day,code),
    CHECK (jsonb_typeof(evidence)='object'
       AND evidence ?& ARRAY['v','day','code','batch_id','quote','history','control','official']
       AND evidence->>'code'=code AND evidence->>'batch_id'=batch_id
       AND (evidence->>'day')::date=day AND evidence->>'v'='1')
);

-- One durable task per Beijing slot. The attempt number fences a restarted worker.
CREATE TABLE IF NOT EXISTS jkc_ingest_job (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    kind text NOT NULL CHECK (kind ~ '^[a-z_]{1,32}$'),
    day date NOT NULL,
    slot int NOT NULL CHECK(slot BETWEEN 0 AND 86399),
    due_at timestamptz NOT NULL,
    deadline timestamptz NOT NULL,
    state text NOT NULL DEFAULT 'ready' CHECK(state IN
        ('ready','running','retry','complete','partial','failed','retained','expired','manual','confirmed')),
    attempt int NOT NULL DEFAULT 0 CHECK(attempt>=0),
    budget int NOT NULL CHECK(budget BETWEEN 1 AND 12),
    lease_until timestamptz,
    result jsonb NOT NULL DEFAULT '{}'::jsonb,
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    UNIQUE(kind,day,slot),
    CHECK((state='running') = (lease_until IS NOT NULL))
);
CREATE INDEX IF NOT EXISTS jkc_ingest_job_due ON jkc_ingest_job(due_at)
    WHERE state IN ('ready','running','retry');

CREATE TABLE IF NOT EXISTS jkc_ingest_issue (
    day date NOT NULL,
    kind text NOT NULL,
    code text NOT NULL CHECK (code ~ '^[0-9]{6}$'),
    source text NOT NULL,
    reason text NOT NULL,
    attempts int NOT NULL DEFAULT 1,
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    resolved_at timestamptz,
    PRIMARY KEY(day,kind,code,source)
);
CREATE INDEX IF NOT EXISTS jkc_ingest_issue_open ON jkc_ingest_issue(kind,day,code)
    WHERE resolved_at IS NULL;

-- Only codes actually returned by INSERT, never a planned addition.
CREATE TABLE IF NOT EXISTS jkc_ingest_addition (
    day date NOT NULL,
    code text NOT NULL CHECK(code ~ '^[0-9]{6}$'),
    category text NOT NULL,
    source text NOT NULL,
    PRIMARY KEY(day,code,category)
);

CREATE TABLE IF NOT EXISTS jkc_ingest_info (
    day date NOT NULL,
    code text NOT NULL CHECK (code ~ '^[0-9]{6}$'),
    position int NOT NULL CHECK(position BETWEEN 0 AND 9999),
    lane text NOT NULL CHECK(lane IN ('priority','retry','rotation','repair','holdings')),
    basic text NOT NULL DEFAULT 'pending',
    fee text NOT NULL DEFAULT 'pending',
    holdings text NOT NULL DEFAULT 'pending',
    attempts int NOT NULL DEFAULT 0,
    source_hash text,
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(day,code,lane)
);
CREATE INDEX IF NOT EXISTS jkc_ingest_info_rotation ON jkc_ingest_info(day DESC,position DESC)
    WHERE lane='rotation';

CREATE TABLE IF NOT EXISTS jkc_ingest_listing (
    code text PRIMARY KEY CHECK (code ~ '^[0-9]{6}$'),
    inception_date date,
    listed_on date,
    listing_source text,
    observed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    CHECK(listed_on IS NULL OR listing_source IN ('sse','szse','listing_notice'))
);
CREATE TABLE IF NOT EXISTS jkc_ingest_attempt (
    job_id bigint NOT NULL REFERENCES jkc_ingest_job(id),
    attempt int NOT NULL,
    started_at timestamptz NOT NULL,
    finished_at timestamptz,
    result jsonb NOT NULL DEFAULT '{}'::jsonb,
    state text NOT NULL DEFAULT 'running',
    PRIMARY KEY(job_id,attempt)
);

-- Fingerprint only changes on new admissible evidence, never on dispatch.
CREATE TABLE IF NOT EXISTS jkc_ingest_recheck (
    day date NOT NULL,
    code text NOT NULL CHECK (code ~ '^[0-9]{6}$'),
    reason text NOT NULL,
    detected_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    claimed_at timestamptz,
    PRIMARY KEY(day,code,reason)
);
-- Raw public feed digest + whitelisted normalized fields. Failed reads cannot
-- masquerade as observations, and this journal is independent from daily bars.
CREATE TABLE IF NOT EXISTS jkc_ingest_observation (
    day date NOT NULL,
    code text NOT NULL CHECK (code ~ '^[15][0-9]{5}$'),
    market text NOT NULL CHECK (market IN ('SZ','SH')),
    source text NOT NULL CHECK (source IN ('sse','szse','eastmoney','tencent_kline','eastmoney_kline')),
    unit text NOT NULL,
    taken_at timestamptz NOT NULL,
    sha256 text NOT NULL CHECK (sha256 ~ '^[a-f0-9]{64}$'),
    sample jsonb NOT NULL,
    first_seen_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    available_at timestamptz,
    source_version text NOT NULL DEFAULT 'public-v1',
    PRIMARY KEY(day,code,source,sha256),
    CHECK ((taken_at AT TIME ZONE 'Asia/Shanghai')::date=day)
);
CREATE INDEX IF NOT EXISTS jkc_ingest_observation_day ON jkc_ingest_observation(day,source,code,taken_at DESC);

-- Adjusted prices remain a separate series with an explicit basis.
CREATE TABLE IF NOT EXISTS jkc_ingest_adjusted (
    code text NOT NULL CHECK (code ~ '^[15][0-9]{5}$'),
    day date NOT NULL,
    as_of date NOT NULL CHECK(as_of>=day),
    close numeric(16,6) NOT NULL CHECK(close>0 AND close<'Infinity'::numeric),
    source text NOT NULL CHECK (source='tencent_qfq'),
    sha256 text NOT NULL CHECK(sha256 ~ '^[a-f0-9]{64}$'),
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(code,day,as_of)
);
CREATE TABLE IF NOT EXISTS jkc_ingest_probe (
    day date PRIMARY KEY,
    used integer NOT NULL DEFAULT 0 CHECK(used BETWEEN 0 AND 120)
);
-- Only a later transaction observing this commit can stamp available_at.
CREATE TABLE IF NOT EXISTS jkc_ingest_fact (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    day date NOT NULL,
    kind text NOT NULL,
    code text NOT NULL,
    source text NOT NULL,
    source_version text NOT NULL DEFAULT 'public-v1',
    source_at timestamptz,
    zone text NOT NULL DEFAULT 'Asia/Shanghai',
    observed_at timestamptz NOT NULL,
    available_at timestamptz,
    quality text NOT NULL CHECK(quality IN ('measured','estimated','missing','adjusted','confirmed','verified_zero')),
    unit text NOT NULL,
    batch_id text NOT NULL,
    digest text NOT NULL CHECK(digest ~ '^[a-f0-9]{64}$'),
    value jsonb NOT NULL,
    prior_id bigint,
    UNIQUE(day,kind,code,batch_id)
);
CREATE INDEX IF NOT EXISTS jkc_ingest_fact_latest ON jkc_ingest_fact(kind,code,day,id DESC);
CREATE INDEX IF NOT EXISTS jkc_ingest_fact_unseen ON jkc_ingest_fact(id) WHERE available_at IS NULL;
CREATE INDEX IF NOT EXISTS jkc_ingest_obs_unseen ON jkc_ingest_observation(day) WHERE available_at IS NULL;

CREATE TABLE IF NOT EXISTS jkc_ingest_nav_order (
    code text NOT NULL,
    nav_date date NOT NULL,
    nav numeric(12,4) NOT NULL CHECK(nav>0 AND nav<'Infinity'::numeric),
    observed_at timestamptz NOT NULL,
    batch_id text NOT NULL,
    schedule_epoch bigint NOT NULL,
    purchase_status text NOT NULL,
    redeem_status text NOT NULL,
    nav_change_pct numeric,
    sha256 text NOT NULL,
    PRIMARY KEY(code,nav_date)
);
-- Limited originals for independent closing witnesses. No credentials or private API data.
CREATE TABLE IF NOT EXISTS jkc_ingest_original (
    day date NOT NULL,
    source text NOT NULL,
    sha256 text NOT NULL CHECK(sha256 ~ '^[a-f0-9]{64}$'),
    captured_at timestamptz NOT NULL,
    source_version text NOT NULL DEFAULT 'public-v1',
    body bytea NOT NULL CHECK (octet_length(body) BETWEEN 1 AND 4194304),
    retained_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(day,source,sha256)
);
COMMIT;
