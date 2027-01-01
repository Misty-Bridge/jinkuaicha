-- Install by a separate DDL owner. Two new tables only. No business table writes.
BEGIN;
SET LOCAL lock_timeout='150ms';
CREATE TABLE public.jkc_late_amount (
    fingerprint text PRIMARY KEY CHECK(fingerprint ~ '^[a-f0-9]{64}$'),
    day date NOT NULL,
    code text NOT NULL CHECK(code ~ '^1[0-9]{5}$'),
    legacy_sha text NOT NULL CHECK(legacy_sha ~ '^[a-f0-9]{64}$'),
    daily_sha text NOT NULL CHECK(daily_sha ~ '^[a-f0-9]{64}$'),
    raw_cny numeric NOT NULL CHECK(raw_cny>0 AND raw_cny<99999999999999.995 AND scale(raw_cny)<=6),
    first_received timestamptz NOT NULL,
    recorded timestamptz NOT NULL DEFAULT clock_timestamp(),
    proof jsonb NOT NULL CHECK(jsonb_typeof(proof)='object' AND proof->>'version'='late-sz-etf-1'),
    CHECK(first_received<=recorded AND (first_received AT TIME ZONE 'Asia/Shanghai')::date>day)
);
CREATE INDEX jkc_late_amount_day ON public.jkc_late_amount(day,code,recorded);
CREATE TABLE public.jkc_late_freeze (
    run_key text NOT NULL CHECK(run_key ~ '^[a-z0-9_-]{1,64}$'),
    day date NOT NULL,
    code text NOT NULL CHECK(code ~ '^1[0-9]{5}$'),
    deadline_ms bigint NOT NULL,
    locked timestamptz NOT NULL DEFAULT clock_timestamp(),
    result jsonb NOT NULL CHECK(jsonb_typeof(result)='object'),
    PRIMARY KEY (run_key,day,code),
    CHECK(extract(epoch FROM locked)*1000 <= deadline_ms)
);
REVOKE ALL ON public.jkc_late_amount,public.jkc_late_freeze FROM PUBLIC;
COMMIT;
