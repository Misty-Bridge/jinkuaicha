-- PostgreSQL 14. Provision separately as an owner. Authority starts empty.
-- No DELETE/UPDATE grants on receipts, no DDL privileges for workers.
BEGIN;
CREATE TABLE IF NOT EXISTS jkc_archive_authority (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    first_day date NOT NULL,
    last_day date NOT NULL CHECK (last_day >= first_day)
);
CREATE TABLE IF NOT EXISTS jkc_archive_revision (
    trade_date date NOT NULL,
    revision integer NOT NULL CHECK (revision > 0),
    batch_id varchar(36) NOT NULL UNIQUE,
    request_hash char(64) NOT NULL,
    evidence_hash char(64) NOT NULL,
    state text NOT NULL CHECK (state IN ('failed','partial','complete','manual')),
    expected integer NOT NULL CHECK (expected >= 0),
    price_saved integer NOT NULL CHECK (price_saved >= 0),
    saved integer NOT NULL CHECK (saved BETWEEN price_saved AND expected),
    receipt jsonb NOT NULL CHECK (jsonb_typeof(receipt)='object'),
    recorded_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY (trade_date,revision),
    CHECK (state <> 'complete' OR (expected > 0 AND expected=saved AND price_saved*100>=95*expected)),
    CHECK (state <> 'partial' OR (saved < expected AND price_saved*100>=95*expected))
);
-- A read-only, externally reviewed ledger. An archive process must never
-- be able to author its own exception. It is empty on a fresh installation.
CREATE TABLE IF NOT EXISTS jkc_archive_excerpt_release (
    release_id text PRIMARY KEY CHECK (release_id ~ '^[a-zA-Z0-9_.-]{1,80}$'),
    day date NOT NULL CHECK (day IN (date '2026-12-28',date '2026-12-29')),
    batch_id text NOT NULL CHECK (length(batch_id) BETWEEN 1 AND 128),
    manifest jsonb NOT NULL CHECK (jsonb_typeof(manifest)='object'
              AND manifest ?& ARRAY['files','codes']
              AND jsonb_typeof(manifest->'codes')='array'
              AND jsonb_typeof(manifest->'files')='object'),
    reviewed_at timestamptz NOT NULL DEFAULT clock_timestamp()
);
COMMIT;
