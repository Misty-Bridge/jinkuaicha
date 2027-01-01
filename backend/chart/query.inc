R"CHART(
WITH hist AS NOT MATERIALIZED (
 SELECT trade_date,close,nav,nav_date,volume,amount,change_pct,float_share,turnover_rate,data_source,
 CASE WHEN lower(trim(coalesce(data_source,'')))='fallback' THEN 'fallback'
      WHEN lower(trim(coalesce(data_source,''))) ~ '(qfq|hfq|前复权|后复权|^复权$|(^|[^a-z])adjusted([^a-z]|$))' THEN 'adjusted'
      ELSE 'stored' END basis
 FROM public.fund_daily WHERE code=$1 AND trade_date<=(current_timestamp AT TIME ZONE 'Asia/Shanghai')::date
), priced AS NOT MATERIALIZED (
 SELECT *,CASE WHEN close>0 AND close<'Infinity'::numeric AND basis='stored'
  AND (volume>0 OR (volume IS NULL AND data_source IS DISTINCT FROM 'qt_close')) THEN close END AS px,
 CASE WHEN nav_date<=trade_date AND nav>0 AND nav<'Infinity'::numeric THEN nav END AS valid_nav FROM hist
), shown AS MATERIALIZED (
 SELECT * FROM priced ORDER BY trade_date DESC LIMIT $2
), extended AS (
 SELECT *,true AS display FROM shown UNION ALL
 (SELECT *,false FROM priced WHERE trade_date<(SELECT min(trade_date) FROM shown) AND px IS NOT NULL
  ORDER BY trade_date DESC LIMIT 2)
), points AS MATERIALIZED (
 SELECT *,round((px-valid_nav)*100/valid_nav,4) rate,
 count(px) OVER (ORDER BY trade_date) AS n FROM extended
), avgs AS MATERIALIZED (
 SELECT n,round(avg(rate) OVER (ORDER BY n ROWS BETWEEN 2 PRECEDING AND CURRENT ROW),4) avg3
 FROM points WHERE px IS NOT NULL
)
SELECT to_jsonb(result) FROM points p LEFT JOIN avgs USING(n)
LEFT JOIN LATERAL (
 SELECT e.est_nav,e.est_change_pct,e.nav,e.snapshot_time
 FROM public.fund_est_nav e
 WHERE e.code=$1 AND e.trade_date=p.trade_date
 AND (e.snapshot_time AT TIME ZONE 'Asia/Shanghai')::date=p.trade_date
 AND (e.snapshot_time AT TIME ZONE 'Asia/Shanghai')::time BETWEEN time '15:00' AND time '15:10'
 AND e.est_nav>0 AND e.nav IS NOT DISTINCT FROM
 (SELECT f.nav FROM public.fund_est_nav f WHERE f.code=$1 AND f.trade_date=p.trade_date ORDER BY f.snapshot_time LIMIT 1)
 ORDER BY e.snapshot_time DESC LIMIT 1
) e ON true
CROSS JOIN LATERAL (SELECT abs(e.est_change_pct)>=0.000000001 OR abs(e.est_nav-e.nav)>0.000000001 AS valid,
 CASE WHEN p.volume>0 AND p.turnover_rate>0 THEN p.volume::numeric/p.turnover_rate END implied) calc
CROSS JOIN LATERAL (
 SELECT p.trade_date AS date, CASE WHEN px IS NOT NULL THEN p.trade_date END AS price_date,
 p.data_source AS price_source,p.basis AS price_basis,px AS price,valid_nav AS nav,
 CASE WHEN valid_nav IS NOT NULL THEN p.nav_date END AS nav_date,
 CASE WHEN calc.valid THEN e.est_nav END AS est_nav,
 CASE WHEN calc.valid THEN to_char(e.snapshot_time AT TIME ZONE 'UTC','YYYY-MM-DD"T"HH24:MI:SS') ||
 CASE WHEN extract(microseconds FROM e.snapshot_time)::int%1000000=0 THEN '' ELSE to_char(e.snapshot_time AT TIME ZONE 'UTC','.US') END || '+00:00' END AS est_nav_time,
 CASE WHEN p.nav_date=p.trade_date THEN valid_nav END AS est_nav_realized,
 p.rate AS premium_rate,
 CASE WHEN basis='stored' THEN volume END AS volume,
 CASE WHEN basis='stored' THEN amount END AS amount,
 CASE WHEN basis='stored' THEN change_pct END AS change_pct,
 CASE WHEN float_share>0 OR basis<>'stored' OR implied IS NULL THEN float_share
      WHEN mod(implied*100,2)=0.5 THEN trunc(implied,2) ELSE round(implied,2) END AS on_exchange_shares,
 CASE WHEN basis='stored' THEN turnover_rate END AS turnover_rate,avg3 AS avg_premium_3d
) result
WHERE p.display ORDER BY p.trade_date
)CHART"
