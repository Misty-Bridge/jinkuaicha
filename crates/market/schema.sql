-- Empty isolated schema only. Based on backend-v2/migration.py and migrate_est_nav.sql.
CREATE TABLE fund_info (
        code               VARCHAR(6) PRIMARY KEY,
        name               VARCHAR(100) NOT NULL,
        fund_type          VARCHAR(20),
        index_code         VARCHAR(200),
        market             CHAR(2) NOT NULL,
        aum                NUMERIC(16,2),
        listing_date       DATE,
        redeem_days        INTEGER DEFAULT 2,
        qdii_quota_status  VARCHAR(20) DEFAULT 'open',
        updated_at         TIMESTAMPTZ DEFAULT NOW()
    );
CREATE TABLE fund_daily (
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
        suspension_status VARCHAR(20),
        nav_type           VARCHAR(20) DEFAULT 'confirmed',
        nav_source         VARCHAR(20),
        data_source        VARCHAR(20),
        float_share        NUMERIC(16,2),
        total_share        NUMERIC(16,2),
        premium_rate       NUMERIC(10,4),
        turnover_rate      NUMERIC(10,4),
        change_pct         NUMERIC(10,4),
        fetch_batch_id     VARCHAR(36),
        created_at         TIMESTAMPTZ DEFAULT NOW(),
        updated_at         TIMESTAMPTZ DEFAULT NOW(),
        PRIMARY KEY (code, trade_date)
    );
CREATE TABLE fund_fee (
        code                VARCHAR(6) PRIMARY KEY,
        purchase_fee_rate   NUMERIC(10,4),
        redemption_fee_rate NUMERIC(10,4),
        purchase_limit      NUMERIC(16,2),
        purchase_status     VARCHAR(20),
        redeem_status       VARCHAR(20),
        fetched_at          TIMESTAMPTZ DEFAULT NOW()
    );
CREATE TABLE fund_holdings (
        code               VARCHAR(6) PRIMARY KEY,
        quarter            VARCHAR(10),
        report_date        DATE,
        holdings           JSONB NOT NULL DEFAULT '[]',
        updated_at         TIMESTAMPTZ DEFAULT NOW()
    );
CREATE TABLE fund_code_list (
        code               VARCHAR(6) PRIMARY KEY,
        name               VARCHAR(100),
        market             CHAR(2) NOT NULL,
        last_seen          DATE NOT NULL,
        updated_at         TIMESTAMPTZ DEFAULT NOW()
    );
CREATE TABLE fund_category (
        code               VARCHAR(6) NOT NULL,
        category           VARCHAR(20) NOT NULL,
        PRIMARY KEY (code, category)
    );
CREATE TABLE asset_master (
        code               VARCHAR(12) PRIMARY KEY,
        name               VARCHAR(100) NOT NULL,
        asset_type         VARCHAR(20),
        market             CHAR(2),
        updated_at         TIMESTAMPTZ DEFAULT NOW()
    );
CREATE TABLE fund_asset_map (
        fund_code          VARCHAR(6) NOT NULL,
        asset_code         VARCHAR(12) NOT NULL,
        report_date        DATE NOT NULL,
        weight             NUMERIC(8,4),
        created_at         TIMESTAMPTZ DEFAULT NOW(),
        PRIMARY KEY (fund_code, asset_code, report_date)
    );
CREATE TABLE trade_calendar (
        trade_date         DATE PRIMARY KEY,
        is_trading         BOOLEAN NOT NULL DEFAULT TRUE
    );
CREATE TABLE fund_est_nav (
        code               VARCHAR(6) NOT NULL,
        trade_date         DATE NOT NULL,
        snapshot_time      TIMESTAMPTZ NOT NULL DEFAULT NOW(),
        est_nav            NUMERIC(12,4),
        est_change_pct     NUMERIC(10,4),
        holdings_contrib   NUMERIC(10,4),
        index_contrib      NUMERIC(10,4),
        coverage           NUMERIC(10,4),
        nav                NUMERIC(12,4),
        created_at         TIMESTAMPTZ DEFAULT NOW(),
        PRIMARY KEY (code, trade_date, snapshot_time)
    );
CREATE MATERIALIZED VIEW fund_snapshot AS
SELECT
    fi.code,
    fi.name,
    fi.fund_type,
    fi.market,
    fd.trade_date,
    fd.close,
    fd.nav,
    fd.premium_rate,
    fd.turnover_rate,
    fd.change_pct,
    fd.amount,
    fd.volume,
    fd.float_share,
    fd.suspension_status,
    COALESCE(fd.suspension_status = 'suspended', FALSE) AS is_suspended,
    fi.aum,
    -- purchase_status / category 用标量子查询而不是 JOIN：
    -- 保证每个 code 恰好取到一个值，避免行数膨胀破坏 idx_snapshot_code 唯一索引。
    (SELECT ff.purchase_status FROM fund_fee ff
      WHERE ff.code = fi.code LIMIT 1) AS purchase_status,
    -- 一个 code 可能同时挂在多个类别下，而 API 的 filter=lof/etf 需要单一值。
    -- 按固定优先级取第一个，保证每次刷新的结果稳定可复现。
    COALESCE((
        SELECT fc.category FROM fund_category fc
        WHERE fc.code = fi.code
        ORDER BY CASE fc.category
                   WHEN 'ETF' THEN 1 WHEN 'LOF' THEN 2 WHEN 'REITs' THEN 3
                   ELSE 4 END, fc.category
        LIMIT 1), '') AS category
FROM fund_info fi
LEFT JOIN LATERAL (
    SELECT * FROM fund_daily
    WHERE code = fi.code
      AND close IS NOT NULL
    ORDER BY trade_date DESC LIMIT 1
) fd ON TRUE;
CREATE UNIQUE INDEX idx_snapshot_code ON fund_snapshot(code);
CREATE TABLE asset_daily (
 code VARCHAR(12) NOT NULL,
 trade_date DATE NOT NULL,
 close NUMERIC(12,4),
 change_pct NUMERIC(10,4),
 volume BIGINT,
 amount NUMERIC(16,2),
 created_at TIMESTAMPTZ DEFAULT NOW(),
 PRIMARY KEY (code,trade_date)
) PARTITION BY RANGE (trade_date);
CREATE TABLE asset_daily_default PARTITION OF asset_daily DEFAULT;
CREATE INDEX idx_asset_funds ON fund_asset_map(asset_code,weight DESC,fund_code);
-- API reads the verified view only. No historical backfill.
CREATE TABLE fund_est_evidence (
    code varchar(6) NOT NULL, trade_date date NOT NULL, snapshot_time timestamptz NOT NULL,
    source text NOT NULL CHECK (source IN ('f10_dated','official_statement')),
    quarter text NOT NULL,
    report_date date NOT NULL CHECK (trade_date-report_date BETWEEN 0 AND 200),
    holdings jsonb NOT NULL CHECK (jsonb_typeof(holdings)='array' AND jsonb_array_length(holdings) BETWEEN 1 AND 10),
    revision bigint NOT NULL CHECK (revision>0),
    inputs jsonb NOT NULL CHECK (jsonb_typeof(inputs)='object' AND inputs<>'{}'::jsonb),
    slice jsonb NOT NULL CHECK (jsonb_typeof(slice)='object'),
    CHECK ((inputs->>'model'='jkc_market.estimate.v1'
        AND inputs->'base'=slice->'nav'
        AND jsonb_typeof(inputs->'nav_date')='string'
        AND (inputs->>'nav_date')::date BETWEEN trade_date-14 AND trade_date
        AND jsonb_array_length(inputs->'weights') BETWEEN 1 AND 10
        AND jsonb_array_length(inputs->'pairs')=jsonb_array_length(inputs->'weights')
        AND jsonb_typeof(inputs->'observed_beijing')='object'
        AND inputs->'observed_beijing'<>'{}'::jsonb
        AND inputs ?& ARRAY['index','index_change']) IS TRUE),
    PRIMARY KEY(code,trade_date,snapshot_time),
    FOREIGN KEY(code,trade_date,snapshot_time) REFERENCES fund_est_nav ON DELETE CASCADE,
    CHECK ((snapshot_time AT TIME ZONE 'Asia/Shanghai')::date=trade_date),
    CHECK (quarter=extract(year FROM report_date)::integer::text||'Q'||extract(quarter FROM report_date)::integer::text),
    CHECK ((extract(month FROM report_date),extract(day FROM report_date)) IN ((3,31),(6,30),(9,30),(12,31))),
    CHECK (((slice->>'snapshot_time')::timestamptz=snapshot_time) IS TRUE),
    CHECK (slice ? 'created_at' AND ((slice->>'created_at') IS NULL OR isfinite((slice->>'created_at')::timestamptz)))
);
-- Compare instants independent of writer/reader session time zones.
CREATE VIEW fund_est_verified AS
SELECT a.code,a.trade_date,a.snapshot_time,a.est_nav,a.est_change_pct,
       a.holdings_contrib,a.index_contrib,a.coverage,a.nav
FROM fund_est_nav a JOIN fund_est_evidence p USING(code,trade_date,snapshot_time)
WHERE p.slice-ARRAY['snapshot_time','created_at']=to_jsonb(a)-ARRAY['snapshot_time','created_at']
  AND (p.slice->>'snapshot_time')::timestamptz=a.snapshot_time
  AND (p.slice->>'created_at')::timestamptz IS NOT DISTINCT FROM a.created_at
  AND a.est_nav>0 AND a.nav>0;
