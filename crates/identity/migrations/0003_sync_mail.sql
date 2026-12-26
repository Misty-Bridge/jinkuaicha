-- Private comparison marker, never export it to a client or audit record.
ALTER TABLE jkc_identity.legacy ADD COLUMN IF NOT EXISTS source_revision bytea;
-- Existing rows remain NULL and require a controlled fresh snapshot before replay.
ALTER TABLE jkc_identity.enrollment ADD COLUMN IF NOT EXISTS attempts smallint NOT NULL DEFAULT 0;
ALTER TABLE jkc_identity.enrollment ADD COLUMN IF NOT EXISTS next_attempt timestamptz NOT NULL DEFAULT now();
ALTER TABLE jkc_identity.recovery ADD COLUMN IF NOT EXISTS attempts smallint NOT NULL DEFAULT 0;
ALTER TABLE jkc_identity.recovery ADD COLUMN IF NOT EXISTS next_attempt timestamptz NOT NULL DEFAULT now();
