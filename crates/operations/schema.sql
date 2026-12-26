-- Apply only after the identity migration in a private database.
CREATE SCHEMA IF NOT EXISTS jkc_ops;
CREATE TABLE IF NOT EXISTS jkc_ops.alerts (
 id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
 owner_id uuid NOT NULL REFERENCES jkc_identity.accounts(id),
 name text NOT NULL CHECK(length(name) BETWEEN 1 AND 80),
 fund_code text CHECK(fund_code ~ '^[0-9]{6}$'),
 condition jsonb NOT NULL,
 is_active boolean NOT NULL DEFAULT true,
 created_at timestamptz NOT NULL DEFAULT now(),
 updated_at timestamptz NOT NULL DEFAULT now(),
 last_triggered_at timestamptz,
 last_trade_date date,
 matched_code text
);
CREATE INDEX IF NOT EXISTS alert_owner ON jkc_ops.alerts(owner_id,id DESC);
CREATE TABLE IF NOT EXISTS jkc_ops.audit (
 id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
 actor uuid NOT NULL,
 action text NOT NULL CHECK(action IN ('mv-refresh','cache-clear')),
 status text NOT NULL CHECK(status IN ('started','ok','unavailable','failed')),
 created_at timestamptz NOT NULL DEFAULT now()
);
