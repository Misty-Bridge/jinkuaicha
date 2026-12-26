-- Apply only to a dedicated empty database. No writes to legacy schemas.
CREATE SCHEMA IF NOT EXISTS jkc_identity;
CREATE TABLE IF NOT EXISTS jkc_identity.accounts (
 id uuid PRIMARY KEY,
 email text NOT NULL UNIQUE CHECK(email=lower(email)),
 nickname text NOT NULL DEFAULT '',
 password_hash text,
 state text NOT NULL CHECK(state IN ('pending','active','banned')),
 CHECK(state <> 'active' OR password_hash IS NOT NULL)
);
CREATE TABLE IF NOT EXISTS jkc_identity.sessions (
 digest bytea PRIMARY KEY,
 account_id uuid NOT NULL REFERENCES jkc_identity.accounts,
 expires_at timestamptz NOT NULL
);
CREATE INDEX IF NOT EXISTS sessions_owner ON jkc_identity.sessions(account_id);
CREATE TABLE IF NOT EXISTS jkc_identity.recovery (
 account_id uuid PRIMARY KEY REFERENCES jkc_identity.accounts,
 requested_at timestamptz NOT NULL DEFAULT now(),
 digest bytea UNIQUE,
 expires_at timestamptz
);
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
-- Immutable input to a merge; live edits never update the source snapshot.
CREATE TABLE IF NOT EXISTS jkc_identity.legacy (
 account_id uuid PRIMARY KEY REFERENCES jkc_identity.accounts,
 source text NOT NULL,
 source_role text NOT NULL,
 source_status text NOT NULL,
 snapshot jsonb NOT NULL,
 imported_at timestamptz NOT NULL DEFAULT now()
);
ALTER TABLE jkc_identity.accounts ADD COLUMN IF NOT EXISTS role text NOT NULL DEFAULT 'user' CHECK(role IN ('user','admin'));
ALTER TABLE jkc_identity.accounts ADD COLUMN IF NOT EXISTS avatar_id uuid;
CREATE TABLE IF NOT EXISTS jkc_identity.enrollment (
 email text PRIMARY KEY,
 requested_at timestamptz NOT NULL DEFAULT now(),
 digest bytea UNIQUE,
 expires_at timestamptz
);
ALTER TABLE jkc_identity.accounts ADD COLUMN IF NOT EXISTS last_login timestamptz;
ALTER TABLE jkc_identity.legacy ADD COLUMN IF NOT EXISTS confirmed boolean NOT NULL DEFAULT false;
