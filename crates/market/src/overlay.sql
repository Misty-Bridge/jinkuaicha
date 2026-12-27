-- Joins the current worker point and most recent qualified intraday estimate.
-- Source timestamps have different types. The worker stores China wall time.
LEFT JOIN LATERAL (
 SELECT c.trade_date FROM trade_calendar c
 WHERE c.trade_date=(now() AT TIME ZONE 'Asia/Shanghai')::date AND c.is_trading
) cal ON true
/*price*/
LEFT JOIN LATERAL (
 SELECT p.observed AT TIME ZONE 'Asia/Shanghai' AS price_time,
        CASE p.data->>'suspension_status' WHEN 'suspended' THEN true WHEN 'trading' THEN false END AS suspended,
        (p.data->>'price')::numeric AS price,CASE WHEN p.data->>'estimated' IS DISTINCT FROM 'true' THEN (p.data->>'amount')::numeric END AS amount,
        (p.data->>'volume')::bigint AS volume,(p.data->>'change_pct')::numeric AS change_pct,
        (p.data->>'turnover_rate')::numeric AS turnover_rate
 FROM ingest_point p
 WHERE p.kind='qt' AND p.code=s.code AND p.day=cal.trade_date
 AND p.observed::date=p.day
 AND p.observed<=now() AT TIME ZONE 'Asia/Shanghai'
 AND p.observed>(now() AT TIME ZONE 'Asia/Shanghai')-interval '360 seconds'
 AND CASE WHEN jsonb_typeof(p.data->'price')='number' THEN (p.data->>'price')::numeric>0 ELSE false END
 LIMIT 1
) qt ON true
/*estimate*/
LEFT JOIN LATERAL (
 SELECT x.* FROM (
    SELECT e.nav,e.est_nav,e.est_change_pct,e.coverage,e.holdings_contrib,e.index_contrib,
           e.snapshot_time AS est_nav_time,e.trade_date
    FROM fund_est_verified e
    WHERE e.code=s.code AND e.trade_date=cal.trade_date
      AND e.snapshot_time<=now() AND e.snapshot_time>now()-interval '360 seconds'
      AND (e.snapshot_time AT TIME ZONE 'Asia/Shanghai')::date=e.trade_date
    ORDER BY e.snapshot_time DESC LIMIT 1
 ) x
 WHERE x.est_nav>0 /*guard*/ AND x.nav>0 AND x.nav=s.nav
   AND (abs(x.est_change_pct)>=1e-9 OR abs(x.est_nav-x.nav)>1e-9)
   AND x.nav=(SELECT b.nav FROM fund_est_verified b WHERE b.code=s.code AND b.trade_date=cal.trade_date
              ORDER BY b.snapshot_time LIMIT 1)
) ev ON true
