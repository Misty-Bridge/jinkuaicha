-- Seek the three most recent stored dates up to the business day. A gap
-- in publication (including an exchange closure) must not widen this slice.
-- Older trade and NAV witnesses remain eligible on a per-code basis.
-- Keep this a single PG14-compatible statement in the caller's read snapshot.
WITH RECURSIVE stored_days(day,depth) AS (
    (SELECT trade_date,1 FROM fund_daily
     WHERE trade_date<=$1 ORDER BY trade_date DESC LIMIT 1)
    UNION ALL
    SELECT prev.trade_date,s.depth+1 FROM stored_days s
    CROSS JOIN LATERAL (
        SELECT trade_date FROM fund_daily
        WHERE trade_date<s.day ORDER BY trade_date DESC LIMIT 1
    ) prev
    WHERE s.depth<3
),
roster AS (
    SELECT code,bool_or(category='LOF') AS lof,bool_or(category='ETF') AS etf
    FROM fund_category WHERE category IN ('LOF','ETF') GROUP BY code
),
prices AS NOT MATERIALIZED (
    SELECT code,trade_date,open,high,low,close,volume,amount,nav,nav_date,nav_type,suspension_status,
           data_source,change_pct,turnover_rate,float_share,total_share
    FROM fund_daily WHERE close IS NOT NULL OR data_source='verified_zero' OR suspension_status='suspended'
),
disclosures AS NOT MATERIALIZED (
    SELECT code,trade_date,nav_date,nav FROM fund_daily
    WHERE nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric AND nav_date<=trade_date
),
trades AS NOT MATERIALIZED (
    SELECT code,trade_date,
           CASE WHEN nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric AND nav_date<=trade_date
                THEN round((close-nav)*100/nav,4) END AS rate
    FROM fund_daily d
    WHERE COALESCE(
            d.close>0 AND d.close<'Infinity'::numeric
            AND d.suspension_status IS DISTINCT FROM 'suspended'
            AND (d.open IS NULL OR (d.open>0 AND d.open<'Infinity'::numeric))
            AND (d.high IS NULL OR (d.high<'Infinity'::numeric AND d.high>=greatest(d.open,d.close)))
            AND (d.low IS NULL OR (d.low>0 AND d.low<=least(d.open,d.close)))
            AND (d.volume>0 OR (d.volume IS NULL AND
                 lower(btrim(coalesce(d.data_source,''),E' \t\r\n'))<>'qt_close'))
            AND (d.amount IS NULL OR (d.amount>0 AND d.amount<'Infinity'::numeric) OR
                 (d.amount=0 AND d.volume>0
                  AND lower(btrim(d.data_source,E' \t\r\n')) IN ('tencent_kline','qt_close')
                  AND greatest(d.close,d.open,d.high)*(d.volume::numeric+1)<100))
            AND (CASE WHEN d.data_source IN ('tencent_kline','qt_close','eastmoney_kline') THEN true
                      ELSE lower(btrim(coalesce(d.data_source,''),E' \t\r\n')) !~
                          '(^fallback$|^verified_zero$|qfq|hfq|前复权|后复权|^复权$|(^|[^a-z])adjusted([^a-z]|$))' END)
        ,false)
),
recent_prices AS (
    SELECT DISTINCT ON (code) * FROM prices
    WHERE trade_date=ANY(ARRAY(SELECT day FROM stored_days))
    ORDER BY code,trade_date DESC
),
recent_nav AS (
    SELECT DISTINCT ON (code) * FROM disclosures
    WHERE trade_date=ANY(ARRAY(SELECT day FROM stored_days))
    ORDER BY code,nav_date DESC,trade_date DESC
),
recent_rates AS (
    SELECT code,count(*) AS trades,round(avg(rate),4) AS mean
    FROM (
        SELECT code,rate,row_number() OVER (PARTITION BY code ORDER BY trade_date DESC) AS seq
        FROM trades WHERE trade_date=ANY(ARRAY(SELECT day FROM stored_days))
    ) recent WHERE seq<=3 GROUP BY code
)
SELECT r.lof,r.etf,row_to_json(q) AS row
FROM roster r JOIN fund_info f USING(code)
LEFT JOIN fund_fee fee ON fee.code=r.code
LEFT JOIN recent_prices p ON p.code=r.code
LEFT JOIN recent_nav n ON n.code=r.code
LEFT JOIN recent_rates a ON a.code=r.code
LEFT JOIN LATERAL (
    SELECT p.* WHERE p.trade_date IS NOT NULL
    UNION ALL
    (SELECT * FROM prices WHERE p.trade_date IS NULL AND code=r.code AND trade_date<(SELECT min(day) FROM stored_days)
     ORDER BY trade_date DESC LIMIT 1)
) d ON true
-- If the recent slice has no disclosure, seek the last earlier one
-- by trade day. Looking up the maximum NAV date across all history here
-- could scan every old row just after a long exchange closure.
LEFT JOIN LATERAL (
    SELECT nav,nav_date,trade_date FROM disclosures
    WHERE n.nav_date IS NULL AND code=r.code AND trade_date<(SELECT min(day) FROM stored_days)
        -- A partial (code,nav_date) index, if present, can prove that
        -- no earlier NAV exists before reading legacy rows for this code.
        AND EXISTS (SELECT 1 FROM fund_daily v
                    WHERE v.code=r.code AND v.nav_date<(SELECT min(day) FROM stored_days))
    ORDER BY trade_date DESC LIMIT 1
) backup ON true
-- An earlier row can beat a backdated NAV only between its NAV date
-- and its trade day. For a tie the more recent publication wins.
LEFT JOIN LATERAL (
    SELECT nav,nav_date FROM disclosures
    WHERE coalesce(n.nav_date,backup.nav_date)<coalesce(backup.trade_date,(SELECT min(day) FROM stored_days))
        AND code=r.code AND trade_date<coalesce(backup.trade_date,(SELECT min(day) FROM stored_days))
        AND trade_date>coalesce(n.nav_date,backup.nav_date)
        AND nav_date>coalesce(n.nav_date,backup.nav_date)
    ORDER BY nav_date DESC,trade_date DESC LIMIT 1
) prior ON true
-- Missing NAVs count towards the last three eligible trades, never as a zero.
LEFT JOIN LATERAL (
    SELECT round(avg(rate),4) AS mean
    FROM (
        SELECT rate FROM trades WHERE a.trades IS DISTINCT FROM 3 AND d.trade_date IS NOT NULL
          AND code=r.code AND trade_date<=d.trade_date ORDER BY trade_date DESC LIMIT 3
    ) last_three
) older ON true
CROSS JOIN LATERAL (
    SELECT f.code,f.name,f.fund_type,f.market,f.aum,f.index_code,f.redeem_days,
        CASE WHEN r.lof THEN 'LOF' ELSE 'ETF' END AS category,
        d.trade_date,d.open,d.high,d.low,d.close,d.volume,d.amount,d.nav,d.nav_date,d.nav_type,d.suspension_status,
        d.data_source AS price_source,d.change_pct,d.turnover_rate,d.float_share,d.total_share,
        coalesce(prior.nav,n.nav,backup.nav) AS latest_nav,
        coalesce(prior.nav_date,n.nav_date,backup.nav_date) AS latest_nav_date,
        CASE WHEN a.trades=3 THEN a.mean ELSE older.mean END AS avg_premium_3d,
        fee.purchase_status,fee.redeem_status,fee.purchase_limit,fee.purchase_fee_rate,
        fee.redemption_fee_rate,to_char(fee.fetched_at,'YYYY-MM-DD HH24:MI') AS fetched_at
) q
WHERE r.code ~ '^[0-9]{6}$' AND btrim(f.name)<>''
ORDER BY r.code LIMIT 10001
