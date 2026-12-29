-- Install in a separate application database. Do not use the public market
-- reader or the identity owner for this schema. Runtime DDL is not needed.
BEGIN;
CREATE SCHEMA IF NOT EXISTS jkc_modules;
REVOKE ALL ON SCHEMA jkc_modules FROM PUBLIC;

CREATE TABLE IF NOT EXISTS jkc_modules.formula_group (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    user_id uuid NOT NULL,
    name text NOT NULL CHECK(length(btrim(name)) BETWEEN 1 AND 100),
    description text CHECK(length(description)<=500),
    sort_order integer NOT NULL DEFAULT 0,
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    UNIQUE(user_id,id),
    UNIQUE(user_id,name)
);
CREATE TABLE IF NOT EXISTS jkc_modules.formula (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    user_id uuid NOT NULL,
    group_id bigint,
    name text NOT NULL CHECK(length(btrim(name)) BETWEEN 1 AND 100),
    expression text NOT NULL CHECK(length(btrim(expression)) BETWEEN 1 AND 1000),
    description text CHECK(length(description)<=500),
    sort_order integer NOT NULL DEFAULT 0,
    version integer NOT NULL DEFAULT 1 CHECK(version>0),
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    UNIQUE(user_id,name),
    FOREIGN KEY(user_id,group_id) REFERENCES jkc_modules.formula_group(user_id,id)
);
CREATE INDEX IF NOT EXISTS grouped_formulas ON jkc_modules.formula(user_id,group_id);

CREATE TABLE IF NOT EXISTS jkc_modules.alert (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    user_id uuid NOT NULL,
    name text NOT NULL CHECK(length(btrim(name)) BETWEEN 1 AND 100),
    fund_code text CHECK(fund_code ~ '^[0-9]{6}$'),
    condition jsonb NOT NULL CHECK(jsonb_typeof(condition)='object'),
    is_active boolean NOT NULL DEFAULT true,
    version integer NOT NULL DEFAULT 1 CHECK(version>0),
    last_triggered_at timestamptz,
    last_trade_date date,
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    UNIQUE(user_id,id)
);
CREATE INDEX IF NOT EXISTS active_alerts ON jkc_modules.alert(id) WHERE is_active;

-- At most one logical trigger per rule and trading day. No destination
-- addresses, authentication material or external delivery are stored here.
CREATE TABLE IF NOT EXISTS jkc_modules.alert_event (
    rule_id bigint NOT NULL,
    user_id uuid NOT NULL,
    version integer NOT NULL,
    batch_id text CHECK(length(batch_id) BETWEEN 1 AND 128),
    code text NOT NULL CHECK(code ~ '^[0-9]{6}$'),
    price_date date NOT NULL,
    source_kind text NOT NULL CHECK(source_kind IN ('intraday','closing')),
    source_time timestamptz,
    CHECK(source_kind='closing' OR (batch_id IS NOT NULL AND source_time IS NOT NULL)),
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    CHECK((source_time AT TIME ZONE 'Asia/Shanghai')::date=price_date),
    PRIMARY KEY(rule_id,price_date),
    FOREIGN KEY(user_id,rule_id) REFERENCES jkc_modules.alert(user_id,id) ON DELETE CASCADE
);
CREATE INDEX IF NOT EXISTS alert_event_lookup ON jkc_modules.alert_event(user_id,created_at DESC);

CREATE TABLE IF NOT EXISTS jkc_modules.admin_audit (
    id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
    actor_id uuid NOT NULL,
    action text NOT NULL CHECK(action IN ('cache-clear','mv-refresh')),
    result text NOT NULL CHECK(result IN ('requested','completed','failed','disabled')),
    created_at timestamptz NOT NULL DEFAULT clock_timestamp()
);
REVOKE ALL ON ALL TABLES IN SCHEMA jkc_modules FROM PUBLIC;
COMMIT;
