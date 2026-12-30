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
roster AS NOT MATERIALIZED (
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
valued AS NOT MATERIALIZED (
    SELECT code,trade_date,open,high,low,close,volume,amount,nav,nav_date,nav_type,suspension_status,
           data_source,change_pct,turnover_rate,float_share,total_share,
           COALESCE(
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
        ,false) AS eligible
    FROM fund_daily d
),
trades AS NOT MATERIALIZED (
    SELECT code,trade_date,CASE WHEN nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric AND nav_date<=trade_date
                THEN round((close-nav)*100/nav,4) END AS rate
    FROM valued WHERE eligible
),
recent AS MATERIALIZED (
    SELECT * FROM valued WHERE trade_date=ANY(ARRAY(SELECT day FROM stored_days))
),
recent_prices AS NOT MATERIALIZED (
    SELECT DISTINCT ON (code) code,trade_date,open,high,low,close,volume,amount,nav,nav_date,nav_type,suspension_status,
           data_source,change_pct,turnover_rate,float_share,total_share FROM recent
    WHERE close IS NOT NULL OR data_source='verified_zero' OR suspension_status='suspended'
    ORDER BY code,trade_date DESC
),
recent_nav AS NOT MATERIALIZED (
    SELECT DISTINCT ON (code) code,trade_date,nav_date,nav FROM recent
    WHERE nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric AND nav_date<=trade_date
    ORDER BY code,nav_date DESC,trade_date DESC
),
recent_rates AS (
    SELECT code,count(*) AS trades,round(avg(CASE WHEN nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric AND nav_date<=trade_date
                THEN round((close-nav)*100/nav,4) END),4) AS mean
    FROM recent WHERE eligible GROUP BY code
),
-- Most recent partial trading windows and missing NAVs require older rows.
-- Resolve short gaps in a bounded 28-day window before probing older rows.
-- Broad outages revert to the ordered per-code probes below.
gaps AS MATERIALIZED (
    SELECT r.code,coalesce(s.trades,0) AS trades,s.nav_day IS NULL AS missing_nav
    FROM roster r LEFT JOIN (
        SELECT code,count(*) FILTER (WHERE eligible) AS trades,
               max(trade_date) FILTER (WHERE nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric
                                      AND nav_date<=trade_date) AS nav_day
        FROM recent GROUP BY code
    ) s USING(code)
    WHERE coalesce(s.trades,0)<3 OR s.nav_day IS NULL
    LIMIT 1025
),
short_probe AS MATERIALIZED (
    SELECT current_setting('effective_io_concurrency')::integer>=16
       AND (SELECT count(*) FROM gaps) BETWEEN 16 AND 1024 AS allowed
),
near_dates AS MATERIALIZED (
    SELECT code,
           max(trade_date) FILTER (WHERE close IS NOT NULL OR data_source='verified_zero'
                                   OR suspension_status='suspended') AS price_day,
           max(trade_date) FILTER (WHERE nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric
                                   AND nav_date<=trade_date) AS nav_day,
           count(*) FILTER (WHERE eligible) AS trades
    FROM valued
    WHERE (SELECT allowed FROM short_probe)
        AND (code=ANY(ARRAY(SELECT code FROM gaps WHERE trades<3))
          OR code=ANY(ARRAY(SELECT code FROM gaps WHERE missing_nav)))
        AND trade_date<(SELECT min(day) FROM stored_days)
        AND trade_date>=(SELECT min(day)-28 FROM stored_days)
    GROUP BY code
),
unresolved AS MATERIALIZED (
    SELECT code,g.trades+coalesce(n.trades,0)<3 AS trading,
           g.missing_nav AND n.nav_day IS NULL AS missing_nav
    FROM gaps g LEFT JOIN near_dates n USING(code)
    WHERE (SELECT allowed FROM short_probe)
      AND (g.trades+coalesce(n.trades,0)<3 OR (g.missing_nav AND n.nav_day IS NULL))
    LIMIT 97
),
deep_probe AS MATERIALIZED (
    SELECT (SELECT allowed FROM short_probe) AND (SELECT count(*) FROM unresolved)<=96 AS allowed
),
-- Batch only deep gaps. A missing earlier price witness also proves that
-- no earlier eligible trade can change a partial three-trade average.
deep AS MATERIALIZED (
    SELECT code,
           max(trade_date) FILTER (WHERE close IS NOT NULL OR data_source='verified_zero'
                                   OR suspension_status='suspended') AS price_day,
           max(trade_date) FILTER (WHERE nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric
                                   AND nav_date<=trade_date) AS nav_day
    FROM fund_daily
    WHERE (SELECT allowed FROM deep_probe)
        AND (code=ANY(ARRAY(SELECT code FROM unresolved WHERE trading))
          OR code=ANY(ARRAY(SELECT code FROM unresolved WHERE missing_nav)))
        AND trade_date<(SELECT min(day)-28 FROM stored_days)
    GROUP BY code
),
gap_dates AS MATERIALIZED (
    SELECT code,coalesce(x.price_day,y.price_day) AS price_day,coalesce(x.nav_day,y.nav_day) AS nav_day,
           y.price_day IS NULL AS short_rates
    FROM gaps g LEFT JOIN near_dates x USING(code) LEFT JOIN deep y USING(code)
    WHERE (SELECT allowed FROM deep_probe)
)
SELECT r.lof,r.etf,row_to_json(q) AS row
FROM roster r JOIN fund_info f USING(code)
LEFT JOIN fund_fee fee ON fee.code=r.code
LEFT JOIN recent_prices p ON p.code=r.code
LEFT JOIN recent_nav n ON n.code=r.code
LEFT JOIN recent_rates a ON a.code=r.code
LEFT JOIN gap_dates g ON g.code=r.code
LEFT JOIN LATERAL (
    SELECT p.* WHERE p.trade_date IS NOT NULL
    UNION ALL
    SELECT * FROM prices WHERE p.trade_date IS NULL AND code=r.code AND trade_date=g.price_day
    UNION ALL
    (SELECT * FROM prices WHERE p.trade_date IS NULL AND NOT (SELECT allowed FROM deep_probe)
        AND code=r.code AND trade_date<(SELECT min(day) FROM stored_days)
     ORDER BY trade_date DESC LIMIT 1)
) d ON true
LEFT JOIN LATERAL (
    SELECT nav,nav_date,trade_date FROM disclosures
    WHERE n.nav_date IS NULL AND code=r.code AND trade_date=g.nav_day
    UNION ALL
    (SELECT nav,nav_date,trade_date FROM disclosures
    WHERE n.nav_date IS NULL AND NOT (SELECT allowed FROM deep_probe)
        AND code=r.code AND trade_date<(SELECT min(day) FROM stored_days)
        AND EXISTS (SELECT 1 FROM fund_daily v
                    WHERE v.code=r.code AND v.nav_date<(SELECT min(day) FROM stored_days))
    ORDER BY trade_date DESC LIMIT 1)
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
          AND code=r.code AND trade_date<=d.trade_date
          AND trade_date>=CASE WHEN g.short_rates THEN (SELECT min(day)-28 FROM stored_days)
                               ELSE '-infinity'::date END
        ORDER BY trade_date DESC LIMIT 3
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
