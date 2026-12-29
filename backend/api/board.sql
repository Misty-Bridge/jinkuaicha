-- Run in the same read-only snapshot as the calendar and accepted generation.
-- A NAV-only row must not replace the last witnessed price day. The bounded
-- lateral scans follow the (code,trade_date) key rather than the full history.
WITH roster AS (
    SELECT code, bool_or(category='LOF') AS lof, bool_or(category='ETF') AS etf
    FROM fund_category WHERE category IN ('LOF','ETF') GROUP BY code
)
SELECT r.lof,r.etf,row_to_json(q) AS row
FROM roster r JOIN fund_info f USING(code)
LEFT JOIN fund_fee fee ON fee.code=r.code
LEFT JOIN LATERAL (
    SELECT trade_date,open,high,low,close,volume,amount,nav,nav_date,nav_type,suspension_status,
           data_source,change_pct,turnover_rate,float_share,total_share
    FROM fund_daily
    WHERE code=r.code AND trade_date<=$1 AND
        (close IS NOT NULL OR data_source='verified_zero' OR suspension_status='suspended')
    ORDER BY trade_date DESC LIMIT 1
) d ON true
LEFT JOIN LATERAL (
    SELECT nav,nav_date,trade_date FROM fund_daily
    WHERE code=r.code AND trade_date<=$1 AND nav_type='confirmed'
        AND nav>0 AND nav<'Infinity'::numeric AND nav_date<=trade_date
    ORDER BY trade_date DESC LIMIT 1
) n ON true
-- The newest row may carry an older disclosed NAV. Only rows between that
-- NAV date and its trade date can have a later confirmed disclosure.
LEFT JOIN LATERAL (
    SELECT nav,nav_date FROM fund_daily
    WHERE n.nav_date<n.trade_date AND code=r.code AND trade_date<n.trade_date
        AND trade_date>n.nav_date AND nav_type='confirmed'
        AND nav>0 AND nav<'Infinity'::numeric AND nav_date<=trade_date AND nav_date>n.nav_date
    ORDER BY nav_date DESC,trade_date DESC LIMIT 1
) later_nav ON true
LEFT JOIN LATERAL (
    SELECT round(avg(rate),4) AS avg_premium_3d
    FROM (
        SELECT CASE WHEN nav_type='confirmed' AND nav>0 AND nav<'Infinity'::numeric
                         AND nav_date<=trade_date THEN round((close-nav)*100/nav,4) END AS rate
        FROM fund_daily WHERE code=r.code AND trade_date<=$1
          AND suspension_status IS DISTINCT FROM 'suspended'
          AND COALESCE(close>0 AND close<'Infinity'::numeric
              AND (CASE WHEN data_source IN ('tencent_kline','qt_close','eastmoney_kline') THEN true ELSE lower(btrim(coalesce(data_source,''))) !~ '(^fallback$|qfq|hfq|前复权|后复权|^复权$|(^|[^a-z])adjusted([^a-z]|$))' END)
              AND (volume>0 OR (volume IS NULL AND lower(btrim(coalesce(data_source,''),E' \t\r\n'))<>'qt_close')),false)
        ORDER BY trade_date DESC LIMIT 3
    ) last_three
) a ON true
CROSS JOIN LATERAL (
    SELECT f.code,f.name,f.fund_type,f.market,f.aum,f.index_code,f.redeem_days,
        CASE WHEN r.lof THEN 'LOF' ELSE 'ETF' END AS category,
        d.trade_date,d.open,d.high,d.low,d.close,d.volume,d.amount,d.nav,d.nav_date,d.nav_type,d.suspension_status,
        d.data_source AS price_source,d.change_pct,d.turnover_rate,d.float_share,d.total_share,
        coalesce(later_nav.nav,n.nav) AS latest_nav,coalesce(later_nav.nav_date,n.nav_date) AS latest_nav_date,a.avg_premium_3d,
        fee.purchase_status,fee.redeem_status,fee.purchase_limit,fee.purchase_fee_rate,
        fee.redemption_fee_rate,to_char(fee.fetched_at,'YYYY-MM-DD HH24:MI') AS fetched_at
) q
WHERE r.code ~ '^[0-9]{6}$' AND btrim(f.name)<>''
ORDER BY r.code LIMIT 10001
