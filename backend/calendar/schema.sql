-- Optional, standalone calendar role. Do not run on a live database as part of a review.
-- trade_calendar and existing application tables are never replaced.
BEGIN;
SET LOCAL lock_timeout='250ms';
SET LOCAL statement_timeout='2s';
CREATE TABLE IF NOT EXISTS public.jkc_calendar_release (
    trade_year integer PRIMARY KEY CHECK(trade_year BETWEEN 2025 AND 2100),
    version text NOT NULL UNIQUE CHECK(version ~ '^[0-9a-f]{64}$'),
    manifest jsonb NOT NULL CHECK((jsonb_typeof(manifest)='object'
           AND octet_length(manifest::text)<=65536
           AND manifest->>'schema'='cn.exchange.calendar.v1'
           AND manifest->>'timezone'='Asia/Shanghai'
           AND jsonb_typeof(manifest->'days')='object'
           AND version=manifest->>'version' AND trade_year=(manifest->>'year')::integer) IS TRUE),
    sse_body bytea NOT NULL CHECK(octet_length(sse_body) BETWEEN 500 AND 524288),
    szse_body bytea NOT NULL CHECK(octet_length(szse_body) BETWEEN 500 AND 524288),
    installed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    CHECK((encode(sha256(sse_body),'hex')=manifest#>>'{sources,sse,sha256}') IS TRUE),
    CHECK((encode(sha256(szse_body),'hex')=manifest#>>'{sources,szse,sha256}') IS TRUE)
);
CREATE TABLE IF NOT EXISTS public.jkc_calendar_probe (
    local_day date NOT NULL,
    trade_year integer NOT NULL CHECK(trade_year BETWEEN 2025 AND 2100),
    claimed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(local_day,trade_year)
);
COMMIT;
