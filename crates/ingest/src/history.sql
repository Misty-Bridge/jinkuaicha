-- Fill verified gaps only. Detect conflicts before committing the surrounding transaction.
WITH incoming AS MATERIALIZED (
 SELECT * FROM jsonb_to_recordset($1) AS v(code text,trade_date date,open numeric(12,4),
    high numeric(12,4),low numeric(12,4),close numeric(12,4),volume bigint,amount numeric(16,2),
    nav numeric(12,4),nav_date date,turnover_rate numeric(10,4))
), accepted AS MATERIALIZED (
 SELECT i.*,coalesce(i.nav,d.nav) AS base,coalesce(i.nav_date,d.nav_date) AS base_day
 FROM incoming i JOIN trade_calendar t USING(trade_date)
 JOIN fund_info f ON f.code=i.code
 LEFT JOIN fund_daily d ON d.code=i.code AND d.trade_date=i.trade_date
 WHERE t.is_trading AND f.name NOT LIKE '%货币%' AND coalesce(f.fund_type,'') NOT LIKE '货币%'
 AND EXISTS(SELECT FROM fund_category c WHERE c.code=i.code AND c.category IN ('LOF','ETF'))
 AND (d.close IS NULL OR d.close=i.close) AND (d.volume IS NULL OR d.volume=i.volume)
 AND (d.amount IS NULL OR d.amount=i.amount) AND (d.open IS NULL OR d.open=i.open)
 AND (d.high IS NULL OR d.high=i.high) AND (d.low IS NULL OR d.low=i.low)
 AND (i.turnover_rate IS NULL OR d.turnover_rate IS NULL OR i.turnover_rate=d.turnover_rate)
 AND (i.nav IS NULL OR d.nav IS NULL OR (d.nav=i.nav AND d.nav_date=i.nav_date)
      OR (d.nav_date<i.nav_date AND i.nav_date=i.trade_date))
), prepared AS (
 SELECT a.*,p.close AS previous
 FROM accepted a LEFT JOIN LATERAL (
   SELECT close FROM (
     (SELECT close,trade_date FROM fund_daily WHERE code=a.code AND trade_date<a.trade_date AND close>0 ORDER BY trade_date DESC LIMIT 1)
     UNION ALL
     (SELECT close,trade_date FROM accepted WHERE code=a.code AND trade_date<a.trade_date ORDER BY trade_date DESC LIMIT 1)
   ) d ORDER BY trade_date DESC LIMIT 1
 ) p ON true
), saved AS (
 INSERT INTO fund_daily AS d(code,trade_date,open,high,low,close,volume,amount,turnover_rate,
    nav,nav_date,nav_source,data_source,premium_rate,change_pct,suspension_status)
 SELECT code,trade_date,open,high,low,close,volume,amount,turnover_rate,base,base_day,
    CASE WHEN base IS NOT NULL THEN 'batch' END,'batch',
    round((close-base)*100/nullif(base,0),4),round((close-previous)*100/nullif(previous,0),4),
    CASE WHEN volume>0 THEN 'trading' ELSE 'unknown' END
 FROM prepared
 ON CONFLICT(code,trade_date) DO UPDATE SET
    open=excluded.open,high=excluded.high,low=excluded.low,close=excluded.close,
    volume=excluded.volume,amount=excluded.amount,turnover_rate=coalesce(excluded.turnover_rate,d.turnover_rate),
    nav=excluded.nav,nav_date=excluded.nav_date,
    nav_source=CASE WHEN d.nav_date IS DISTINCT FROM excluded.nav_date THEN excluded.nav_source ELSE d.nav_source END,
    data_source=coalesce(d.data_source,excluded.data_source),
    premium_rate=excluded.premium_rate,change_pct=coalesce(d.change_pct,excluded.change_pct),
    suspension_status=CASE WHEN excluded.suspension_status='unknown' AND d.suspension_status='suspended'
       THEN d.suspension_status ELSE excluded.suspension_status END,updated_at=now()
 WHERE d.open IS NULL OR d.high IS NULL OR d.low IS NULL OR d.close IS NULL OR d.volume IS NULL OR d.amount IS NULL
    OR (d.turnover_rate IS NULL AND excluded.turnover_rate IS NOT NULL)
    OR (d.change_pct IS NULL AND excluded.change_pct IS NOT NULL)
    OR (d.nav,d.nav_date,d.premium_rate,d.suspension_status) IS DISTINCT FROM
       (excluded.nav,excluded.nav_date,excluded.premium_rate,
        CASE WHEN excluded.suspension_status='unknown' AND d.suspension_status='suspended'
        THEN d.suspension_status ELSE excluded.suspension_status END)
 RETURNING code
)
SELECT (SELECT count(*) FROM accepted),(SELECT count(*) FROM saved)
