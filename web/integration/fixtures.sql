BEGIN;
        INSERT INTO fund_info(code,name,market,fund_type)
        SELECT lpad(i::text,6,'0'),'合成联调'||i,'SH','指数型-股票'
        FROM generate_series(1,180) i ON CONFLICT DO NOTHING;
        INSERT INTO fund_category(code,category)
        SELECT code,case when code>'000103' then 'ETF' else 'LOF' end FROM fund_info ON CONFLICT DO NOTHING;
        INSERT INTO fund_daily(code,trade_date,close,nav,nav_date,premium_rate,amount,volume,turnover_rate)
        SELECT code,'2026-01-05',0.95+code::int/1000.0,1,'2026-01-02',(code::int-50)/10.0,1000000,800,1.2 FROM fund_info ON CONFLICT DO NOTHING;
        INSERT INTO trade_calendar VALUES ('2026-01-05',true) ON CONFLICT DO NOTHING;
        INSERT INTO fund_fee(code,purchase_fee_rate,redemption_fee_rate,purchase_status,redeem_status) VALUES('000091',0,0,'open','open') ON CONFLICT DO NOTHING;
        REFRESH MATERIALIZED VIEW fund_snapshot;
        COMMIT;
