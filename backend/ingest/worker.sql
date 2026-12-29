-- Worker-only extension. The standalone archive program does not depend on this file.
BEGIN;
CREATE INDEX IF NOT EXISTS jkc_ingest_nav_batch ON jkc_ingest_nav_order(batch_id,code);
CREATE INDEX IF NOT EXISTS jkc_ingest_job_lease ON jkc_ingest_job(kind,lease_until) WHERE state='running';
CREATE TABLE IF NOT EXISTS jkc_ingest_estimate (
    day date PRIMARY KEY,
    slot integer NOT NULL CHECK(slot BETWEEN 0 AND 86399),
    batch_id text NOT NULL,
    generated_at timestamptz NOT NULL,
    data jsonb NOT NULL CHECK(jsonb_typeof(data)='object'),
    meta jsonb NOT NULL CHECK(jsonb_typeof(meta)='object'),
    CHECK((generated_at AT TIME ZONE 'Asia/Shanghai')::date=day)
);
-- 09:25 to 15:10 use the scheduled second, thereafter 86400 + local hour.
-- generated_at is always the real source calculation time, not the intended slot.
CREATE TABLE IF NOT EXISTS jkc_ingest_est_slot (
    day date NOT NULL,
    bucket integer NOT NULL CHECK(bucket BETWEEN 0 AND 86423),
    generated_at timestamptz NOT NULL,
    batch_id text NOT NULL,
    nav_date date NOT NULL CHECK(nav_date<day),
    count integer NOT NULL CHECK(count>0),
    digest text NOT NULL CHECK(digest ~ '^[a-f0-9]{64}$'),
    meta jsonb NOT NULL,
    captured_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(day,bucket),
    UNIQUE(day,generated_at),
    CHECK((generated_at AT TIME ZONE 'Asia/Shanghai')::date=day)
);
CREATE TABLE IF NOT EXISTS jkc_ingest_adjusted_check (
    day date NOT NULL,
    code text NOT NULL CHECK(code ~ '^[15][0-9]{5}$'),
    batch_id text NOT NULL,
    captured_at timestamptz NOT NULL,
    sha256 text NOT NULL CHECK(sha256 ~ '^[a-f0-9]{64}$'),
    changed integer NOT NULL CHECK(changed BETWEEN 0 AND 365),
    PRIMARY KEY(day,code)
);
-- A refusal is sticky across service restarts and alternate host names.
-- Only a fixed source family and time horizon survive, never headers or URLs.
CREATE TABLE IF NOT EXISTS jkc_ingest_pause (
    family text PRIMARY KEY CHECK(family IN ('tencent','eastmoney','sse','szse')),
    until_at timestamptz NOT NULL,
    observed_at timestamptz NOT NULL,
    CHECK(until_at>observed_at)
);
-- First handoff is append-only and independent of the changing task receipts.
-- The old scheduler can only be recognized once. A different digest needs
-- operator review, never an UPDATE or a rolling high-water mark.
CREATE TABLE IF NOT EXISTS public.jkc_ingest_cutover (
    singleton boolean PRIMARY KEY DEFAULT true CHECK(singleton),
    cutover_day date NOT NULL CHECK(isfinite(cutover_day)),
    packet_sha256 text NOT NULL CHECK(packet_sha256 ~ '^[a-f0-9]{64}$'),
    plan_sha256 text NOT NULL CHECK(plan_sha256 ~ '^[a-f0-9]{64}$'),
    legacy_sha256 text NOT NULL CHECK(legacy_sha256 ~ '^[a-f0-9]{64}$'),
    stopped_at timestamptz NOT NULL,
    checked_at timestamptz NOT NULL,
    expires_at timestamptz NOT NULL,
    previous_day date NOT NULL CHECK(isfinite(previous_day) AND previous_day<cutover_day),
    previous_state text NOT NULL CHECK(previous_state IN ('complete','manual')),
    slots jsonb NOT NULL CHECK(jsonb_typeof(slots)='array' AND jsonb_array_length(slots)<=64),
    imported_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    legacy_log_id bigint NOT NULL CHECK(legacy_log_id>=0),
    CHECK (stopped_at<=checked_at AND checked_at<expires_at AND expires_at<=stopped_at+interval '5 minutes'),
    CHECK ((stopped_at AT TIME ZONE 'Asia/Shanghai')::date=cutover_day
       AND (checked_at AT TIME ZONE 'Asia/Shanghai')::date=cutover_day)
);
COMMIT;
