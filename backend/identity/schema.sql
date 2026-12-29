-- Install as the schema owner on a dedicated identity database. Do not run
-- against the market database or use these privileges in the HTTP service.
BEGIN;
SET LOCAL lock_timeout = '2s';
SET LOCAL statement_timeout = '10s';
CREATE SCHEMA IF NOT EXISTS jkc_identity;
REVOKE ALL ON SCHEMA jkc_identity FROM PUBLIC;
SET LOCAL search_path=pg_catalog,jkc_identity;
CREATE TABLE IF NOT EXISTS jkc_identity.accounts (
    id uuid PRIMARY KEY,
    email text NOT NULL UNIQUE CHECK(email=lower(email)),
    nickname text NOT NULL DEFAULT '',
    password_hash text,
    state text NOT NULL CHECK(state IN ('pending','active','banned')),
    role text NOT NULL DEFAULT 'user' CHECK(role IN ('user','admin')),
    avatar_id uuid,
    last_login timestamptz,
    created_at timestamptz DEFAULT now(),
    CHECK(state <> 'active' OR password_hash IS NOT NULL)
);
-- Rust v3 imports already carry the original date inside legacy.snapshot.
-- For in-place schema upgrades use NULL when no trusted creation date exists.
ALTER TABLE jkc_identity.accounts ADD COLUMN IF NOT EXISTS created_at timestamptz;
ALTER TABLE jkc_identity.accounts ALTER COLUMN created_at SET DEFAULT now();
CREATE TABLE IF NOT EXISTS jkc_identity.sessions (
    digest bytea PRIMARY KEY,
    account_id uuid NOT NULL REFERENCES jkc_identity.accounts,
    expires_at timestamptz NOT NULL
);
ALTER TABLE jkc_identity.sessions ADD COLUMN IF NOT EXISTS guard boolean NOT NULL DEFAULT true CHECK(guard);
CREATE INDEX IF NOT EXISTS sessions_owner ON jkc_identity.sessions(account_id);
CREATE INDEX IF NOT EXISTS sessions_expiration ON jkc_identity.sessions(expires_at);
CREATE TABLE IF NOT EXISTS jkc_identity.watchlist (
    account_id uuid NOT NULL REFERENCES jkc_identity.accounts,
    fund_code text NOT NULL CHECK(fund_code ~ '^[0-9]{6}$'),
    added_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY(account_id,fund_code)
);
CREATE TABLE IF NOT EXISTS jkc_identity.settings (
    account_id uuid PRIMARY KEY REFERENCES jkc_identity.accounts,
    prefs jsonb NOT NULL
);
CREATE TABLE IF NOT EXISTS jkc_identity.account_closures (
    account_id uuid PRIMARY KEY REFERENCES jkc_identity.accounts,
    requested_at timestamptz NOT NULL DEFAULT now(),
    avatar_id uuid
);
CREATE TABLE IF NOT EXISTS jkc_identity.audit (
    event_id uuid PRIMARY KEY,
    recorded_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    actor_id uuid,
    target_id uuid NOT NULL,
    action text NOT NULL,
    previous_role text NOT NULL,
    previous_state text NOT NULL,
    resulting_role text NOT NULL,
    resulting_state text NOT NULL,
    revoked_sessions bigint NOT NULL CHECK(revoked_sessions >= 0)
);
CREATE INDEX IF NOT EXISTS audit_target_time ON jkc_identity.audit(target_id,recorded_at);
CREATE TABLE IF NOT EXISTS jkc_identity.legacy (
    account_id uuid PRIMARY KEY REFERENCES jkc_identity.accounts,
    source text NOT NULL,
    source_role text NOT NULL,
    source_status text NOT NULL,
    snapshot jsonb NOT NULL,
    imported_at timestamptz NOT NULL DEFAULT now(),
    confirmed boolean NOT NULL DEFAULT false,
    source_revision bytea
);
CREATE TABLE IF NOT EXISTS jkc_identity.enrollment (
    email text PRIMARY KEY,
    requested_at timestamptz NOT NULL DEFAULT now(),
    digest bytea UNIQUE,
    expires_at timestamptz,
    attempts smallint NOT NULL DEFAULT 0,
    next_attempt timestamptz NOT NULL DEFAULT now()
);
CREATE TABLE IF NOT EXISTS jkc_identity.recovery (
    account_id uuid PRIMARY KEY REFERENCES jkc_identity.accounts,
    requested_at timestamptz NOT NULL DEFAULT now(),
    digest bytea UNIQUE,
    expires_at timestamptz,
    attempts smallint NOT NULL DEFAULT 0,
    next_attempt timestamptz NOT NULL DEFAULT now()
);
CREATE TABLE IF NOT EXISTS jkc_identity.mail_health (
    singleton boolean PRIMARY KEY DEFAULT true CHECK(singleton),
    observed_at timestamptz NOT NULL
);
CREATE TABLE IF NOT EXISTS jkc_identity.throttle (
    bucket bytea PRIMARY KEY CHECK(octet_length(bucket)=32),
    until_at timestamptz NOT NULL,
    hits integer NOT NULL CHECK(hits>0)
);
CREATE INDEX IF NOT EXISTS throttle_expiration ON jkc_identity.throttle(until_at);
-- Small private images can use the existing isolated PG instance. This table
-- is never publicly readable. Avatar support is opt-in even after migration.
CREATE TABLE IF NOT EXISTS jkc_identity.avatars (
    account_id uuid PRIMARY KEY REFERENCES jkc_identity.accounts,
    object_id uuid NOT NULL UNIQUE,
    png bytea NOT NULL CHECK(octet_length(png) BETWEEN 1 AND 1200000),
    saved_at timestamptz NOT NULL DEFAULT now()
);
CREATE TABLE IF NOT EXISTS jkc_identity.import_state (
    singleton boolean PRIMARY KEY DEFAULT true CHECK(singleton),
    revision bytea NOT NULL CHECK(octet_length(revision)=32),
    changed_at timestamptz NOT NULL DEFAULT now(),
    sealed boolean NOT NULL DEFAULT false
);
-- Delivery uses one-use digests. Plaintext proofs are never put in the database.
ALTER TABLE jkc_identity.enrollment ADD COLUMN IF NOT EXISTS delivery text NOT NULL DEFAULT 'queued'
    CHECK(delivery IN ('queued','reserved','accepted','rejected','uncertain'));
ALTER TABLE jkc_identity.recovery ADD COLUMN IF NOT EXISTS delivery text NOT NULL DEFAULT 'queued'
    CHECK(delivery IN ('queued','reserved','accepted','rejected','uncertain'));
-- The delivery process cannot create, increase or renew its own grant.
-- A signed-off remaining allowance is shared by every instance on this DB.
CREATE TABLE IF NOT EXISTS jkc_identity.mail_allowance (
    singleton boolean PRIMARY KEY DEFAULT true CHECK(singleton),
    daily_attempts integer NOT NULL CHECK(daily_attempts BETWEEN 0 AND 200),
    total_attempts integer NOT NULL CHECK(total_attempts BETWEEN 0 AND 2000),
    exclusive boolean NOT NULL DEFAULT false,
    valid_until timestamptz NOT NULL
);
CREATE TABLE IF NOT EXISTS jkc_identity.mail_budget (
    day date PRIMARY KEY,
    attempts integer NOT NULL DEFAULT 0 CHECK(attempts>=0)
);
CREATE INDEX IF NOT EXISTS enrollment_due ON jkc_identity.enrollment(next_attempt)
    WHERE digest IS NULL AND delivery='queued';
CREATE INDEX IF NOT EXISTS recovery_due ON jkc_identity.recovery(next_attempt)
    WHERE digest IS NULL AND delivery='queued';
ALTER TABLE jkc_identity.import_state ADD COLUMN IF NOT EXISTS generation bigint NOT NULL DEFAULT 1
    CHECK(generation BETWEEN 1 AND 1000000000);
-- A restored v3 snapshot is evidence, never a live database. Its rows have
-- no verified generation in this importer. Mark it unavailable even if a
-- service is started against it by mistake. Start actual sync from a fresh DB.
INSERT INTO jkc_identity.import_state(singleton,revision,sealed)
SELECT true,decode(repeat('00',32),'hex'),false
WHERE EXISTS (SELECT FROM jkc_identity.legacy)
ON CONFLICT(singleton) DO NOTHING;
COMMIT;
