WITH recent AS (
 SELECT trade_date AS date,
 CASE WHEN close>0 AND close<'Infinity'::numeric THEN close END AS close,
 CASE WHEN nav>0 AND nav<'Infinity'::numeric THEN nav END AS nav,nav_date,
 CASE WHEN close>0 AND close<'Infinity'::numeric AND nav>0 AND nav<'Infinity'::numeric AND abs(premium_rate)<'Infinity'::numeric THEN premium_rate END AS premium_rate,volume,amount,change_pct,float_share,turnover_rate
 FROM fund_daily WHERE code=$1 ORDER BY trade_date DESC LIMIT ($2::int+2)
), series AS (
 SELECT recent.*,jsonb_agg(premium_rate) OVER (ORDER BY date ROWS BETWEEN 2 PRECEDING AND CURRENT ROW) rates
 FROM recent ORDER BY date DESC LIMIT $2
)
SELECT to_jsonb(s) || jsonb_build_object('est_nav',e.est_nav,'est_change_pct',e.est_change_pct,
 'base_nav',e.nav,'est_nav_time',e.snapshot_time)
FROM series s
LEFT JOIN LATERAL (
 SELECT nav,snapshot_time FROM fund_est_verified WHERE code=$1 AND trade_date=s.date ORDER BY snapshot_time LIMIT 1
) b ON true
LEFT JOIN LATERAL (
 SELECT nav,snapshot_time,est_nav,est_change_pct FROM fund_est_verified
 WHERE code=$1 AND trade_date=s.date AND nav IS NOT DISTINCT FROM b.nav /*guard*/
 AND ((snapshot_time AT TIME ZONE 'Asia/Shanghai')::time <= TIME '15:10' OR snapshot_time=b.snapshot_time)
 ORDER BY snapshot_time DESC LIMIT 1
) e ON true
ORDER BY s.date
