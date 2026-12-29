-- PostgreSQL 14. Bootstrap for empty market databases, not an in-place migration.
-- Run with psql -v ON_ERROR_STOP=1. Production services never own the schema.
BEGIN;

CREATE TABLE IF NOT EXISTS fund_info (
    code               VARCHAR(6) PRIMARY KEY,
    name               VARCHAR(100) NOT NULL,
    short_name         VARCHAR(50),
    fund_type          VARCHAR(20),
    index_code         VARCHAR(200),
    market             CHAR(2) NOT NULL,
    aum                NUMERIC(16,2),
    listing_date       DATE,
    redeem_days        INTEGER DEFAULT 2,
    qdii_quota_status  VARCHAR(20) DEFAULT 'open',
    updated_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS fund_daily (
    code               VARCHAR(6) NOT NULL,
    trade_date         DATE NOT NULL,
    open               NUMERIC(12,4),
    high               NUMERIC(12,4),
    low                NUMERIC(12,4),
    close              NUMERIC(12,4),
    volume             BIGINT,
    amount             NUMERIC(16,2),
    nav                NUMERIC(12,4),
    nav_date           DATE,
    nav_type           VARCHAR(20) DEFAULT 'confirmed',
    nav_source         VARCHAR(20),
    data_source        VARCHAR(20),
    float_share        NUMERIC(16,2),
    total_share        NUMERIC(16,2),
    premium_rate       NUMERIC(10,4),
    turnover_rate      NUMERIC(10,4),
    change_pct         NUMERIC(10,4),
    -- Match the legacy default so tests catch omitted unknown states on pure NAV inserts.
    suspension_status  VARCHAR(20) DEFAULT 'trading',
    fetch_batch_id     VARCHAR(36),
    created_at         TIMESTAMPTZ DEFAULT NOW(),
    updated_at         TIMESTAMPTZ DEFAULT NOW(),
    PRIMARY KEY (code, trade_date)
);

CREATE TABLE IF NOT EXISTS fund_fee (
    code                VARCHAR(6) PRIMARY KEY,
    purchase_fee_rate   NUMERIC(10,4),
    redemption_fee_rate NUMERIC(10,4),
    purchase_limit      NUMERIC(16,2),
    purchase_status     VARCHAR(20),
    redeem_status       VARCHAR(20),
    fetched_at          TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS fund_holdings (
    code               VARCHAR(6) PRIMARY KEY,
    quarter            VARCHAR(10),
    report_date        DATE,
    holdings           JSONB NOT NULL DEFAULT '[]',
    updated_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS fund_code_list (
    code               VARCHAR(6) PRIMARY KEY,
    name               VARCHAR(100),
    market             CHAR(2) NOT NULL,
    last_seen          DATE NOT NULL,
    updated_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS fund_category (
    code               VARCHAR(6) NOT NULL,
    category           VARCHAR(20) NOT NULL,
    PRIMARY KEY (code, category)
);

CREATE TABLE IF NOT EXISTS asset_master (
    code               VARCHAR(12) PRIMARY KEY,
    name               VARCHAR(100) NOT NULL,
    asset_type         VARCHAR(20),
    market             CHAR(2),
    updated_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS asset_daily (
    code               VARCHAR(12) NOT NULL,
    trade_date         DATE NOT NULL,
    close              NUMERIC(12,4),
    change_pct         NUMERIC(10,4),
    volume             BIGINT,
    amount             NUMERIC(16,2),
    created_at         TIMESTAMPTZ DEFAULT NOW(),
    PRIMARY KEY (code, trade_date)
) PARTITION BY RANGE (trade_date);

CREATE TABLE IF NOT EXISTS asset_daily_default PARTITION OF asset_daily DEFAULT;

CREATE TABLE IF NOT EXISTS fund_asset_map (
    fund_code          VARCHAR(6) NOT NULL,
    asset_code         VARCHAR(12) NOT NULL,
    report_date        DATE NOT NULL,
    weight             NUMERIC(8,4),
    created_at         TIMESTAMPTZ DEFAULT NOW(),
    PRIMARY KEY (fund_code, asset_code, report_date)
);

CREATE TABLE IF NOT EXISTS trade_calendar (
    trade_date         DATE PRIMARY KEY,
    is_trading         BOOLEAN NOT NULL DEFAULT TRUE
);

CREATE TABLE IF NOT EXISTS fetch_progress (
    task_name          VARCHAR(50) PRIMARY KEY,
    last_code          VARCHAR(12),
    completed          INTEGER DEFAULT 0,
    total              INTEGER DEFAULT 0,
    failed_codes       JSONB DEFAULT '[]',
    updated_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS job_log (
    id                 SERIAL PRIMARY KEY,
    job_name           VARCHAR(50) NOT NULL,
    status             VARCHAR(20) NOT NULL,
    duration_ms        INTEGER,
    detail             TEXT,
    started_at         TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    finished_at        TIMESTAMPTZ
);

CREATE TABLE IF NOT EXISTS admin_audit_log (
    id                 SERIAL PRIMARY KEY,
    user_id            VARCHAR(64) NOT NULL,
    action             VARCHAR(100) NOT NULL,
    target             VARCHAR(200),
    detail             TEXT,
    created_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS user_formula_group (
    id                 SERIAL PRIMARY KEY,
    user_id            VARCHAR(64) NOT NULL,
    name               VARCHAR(100) NOT NULL,
    description        VARCHAR(500),
    sort_order         INTEGER DEFAULT 0,
    created_at         TIMESTAMPTZ DEFAULT NOW(),
    updated_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS user_formula (
    id                 SERIAL PRIMARY KEY,
    user_id            VARCHAR(64) NOT NULL,
    group_id           INTEGER REFERENCES user_formula_group(id) ON DELETE SET NULL,
    name               VARCHAR(100) NOT NULL,
    expression         TEXT NOT NULL,
    description        VARCHAR(500),
    sort_order         INTEGER DEFAULT 0,
    version            INTEGER DEFAULT 1,
    created_at         TIMESTAMPTZ DEFAULT NOW(),
    updated_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS user_watchlist (
    user_id            VARCHAR(64) NOT NULL,
    fund_code          VARCHAR(6) NOT NULL,
    sort_order         INTEGER DEFAULT 0,
    created_at         TIMESTAMPTZ DEFAULT NOW(),
    PRIMARY KEY (user_id, fund_code)
);

CREATE TABLE IF NOT EXISTS user_alert (
    id                 SERIAL PRIMARY KEY,
    user_id            VARCHAR(64) NOT NULL,
    name               VARCHAR(100) NOT NULL,
    fund_code          VARCHAR(6),
    condition          JSONB NOT NULL,
    is_active          BOOLEAN DEFAULT TRUE,
    email              VARCHAR(255),
    last_triggered_at  TIMESTAMPTZ,
    created_at         TIMESTAMPTZ DEFAULT NOW(),
    updated_at         TIMESTAMPTZ DEFAULT NOW()
);

CREATE TABLE IF NOT EXISTS fund_est_nav (
    code               VARCHAR(6) NOT NULL,
    trade_date         DATE NOT NULL,
    est_nav            NUMERIC(12,4),
    est_change_pct     NUMERIC(10,4),
    holdings_contrib   NUMERIC(10,4),
    index_contrib      NUMERIC(10,4),
    coverage           NUMERIC(10,4),
    nav                NUMERIC(12,4),
    created_at         TIMESTAMPTZ DEFAULT NOW(),
    snapshot_time      TIMESTAMPTZ NOT NULL,
    PRIMARY KEY (code, trade_date, snapshot_time)
);

CREATE INDEX IF NOT EXISTS idx_daily_code_date ON fund_daily (code, trade_date DESC);
CREATE INDEX IF NOT EXISTS idx_daily_date ON fund_daily (trade_date DESC);
CREATE INDEX IF NOT EXISTS idx_holdings_code ON fund_holdings (code);
CREATE INDEX IF NOT EXISTS idx_fam_fund ON fund_asset_map (fund_code);
CREATE INDEX IF NOT EXISTS idx_fam_asset ON fund_asset_map (asset_code);
CREATE INDEX IF NOT EXISTS idx_alerts_active ON user_alert (user_id) WHERE is_active = TRUE;
CREATE INDEX IF NOT EXISTS idx_job_name ON job_log (job_name, started_at DESC);
CREATE INDEX IF NOT EXISTS idx_est_nav_date ON fund_est_nav (trade_date DESC);
CREATE INDEX IF NOT EXISTS idx_est_nav_code_date ON fund_est_nav (code, trade_date DESC, snapshot_time DESC);

CREATE TABLE IF NOT EXISTS archive_activation (
    singleton boolean PRIMARY KEY DEFAULT true CHECK (singleton),
    activated_at timestamptz NOT NULL DEFAULT clock_timestamp()
);
CREATE TABLE IF NOT EXISTS archive_daily (
    trade_date date PRIMARY KEY,
    due_at timestamptz NOT NULL,
    state text NOT NULL CHECK (state IN ('queued','running','failed','partial','complete','manual')),
    run_id text NOT NULL,
    dispatches integer NOT NULL DEFAULT 1,
    attempts integer NOT NULL DEFAULT 0,
    claim_id text,
    retry_at timestamptz,
    reason text,
    expected integer,
    saved integer,
    receipt jsonb,
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp()
);

COMMIT;
