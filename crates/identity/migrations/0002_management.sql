-- Additive. Apply after 0001 in an isolated database.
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
 revoked_sessions bigint NOT NULL CHECK (revoked_sessions >= 0)
);
CREATE INDEX IF NOT EXISTS audit_target_time ON jkc_identity.audit(target_id,recorded_at);
-- The application may append audit events only. Grant privileges separately as deployment owner.
