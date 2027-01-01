R"BRD(
WITH sel AS MATERIALIZED (
 SELECT s.code,s.name,s.fund_type,s.market,s.trade_date,s.category
 FROM public.fund_snapshot s
 WHERE CASE WHEN $1 IN ('LOF','ETF') THEN EXISTS(
  SELECT 1 FROM public.fund_category c WHERE c.code=s.code AND c.category=$1)
 ELSE s.code=$1 END
), hist AS NOT MATERIALIZED (
 SELECT code,trade_date,close,nav,nav_date,volume,amount,data_source,suspension_status,
 change_pct,turnover_rate,float_share,
 CASE WHEN lower(trim(coalesce(data_source,'')))='fallback' THEN 'fallback'
      WHEN lower(trim(coalesce(data_source,''))) ~ '(qfq|hfq|前复权|后复权|^复权$|(^|[^a-z])adjusted([^a-z]|$))' THEN 'adjusted'
      ELSE 'stored' END basis
 FROM public.fund_daily WHERE trade_date <= (current_timestamp AT TIME ZONE 'Asia/Shanghai')::date
), price AS NOT MATERIALIZED (
 SELECT *,close>0 AND close<'Infinity'::numeric AND basis='stored' AND
 (volume>0 OR (volume IS NULL AND data_source IS DISTINCT FROM 'qt_close')) traded FROM hist
)
SELECT to_jsonb(result) FROM sel s LEFT JOIN price d ON d.code=s.code AND d.trade_date=s.trade_date
LEFT JOIN public.fund_fee f ON f.code=s.code
LEFT JOIN public.fund_info i ON i.code=s.code
LEFT JOIN LATERAL (
 SELECT nav,nav_date FROM hist WHERE code=s.code AND nav>0 AND nav_date<=trade_date
 AND trade_date >= (SELECT nav_date FROM hist WHERE code=s.code AND nav>0 AND nav_date<=trade_date
 ORDER BY trade_date DESC LIMIT 1) ORDER BY nav_date DESC,trade_date DESC LIMIT 1
) n ON true
LEFT JOIN LATERAL (
 SELECT round(avg(rate),4) AS avg3 FROM (
 SELECT CASE WHEN nav>0 AND nav_date<=trade_date THEN round((close-nav)*100/nav,4) END rate
 FROM price WHERE code=s.code AND trade_date<=s.trade_date AND coalesce(traded,false)
 ORDER BY trade_date DESC LIMIT 3) r
) av ON true
CROSS JOIN LATERAL (
 SELECT s.*,d.nav,d.nav_date,CASE WHEN d.traded THEN d.close END AS close,
 CASE WHEN (d.volume=0 OR (d.volume IS NULL AND d.data_source='qt_close')) AND d.close>0 AND d.basis='stored'
      THEN d.close END reference_price,d.amount,d.volume,d.data_source AS price_source,coalesce(d.basis,'stored') AS price_basis,
 d.suspension_status,d.change_pct,d.turnover_rate,d.float_share,n.nav AS latest_nav,n.nav_date AS latest_nav_date,
 f.purchase_status,f.redeem_status,f.purchase_limit,f.purchase_fee_rate,f.redemption_fee_rate,
 to_char(f.fetched_at,'YYYY-MM-DD HH24:MI') AS fetched_at,i.aum,av.avg3 AS avg_premium_3d
) result ORDER BY s.code
)BRD"
