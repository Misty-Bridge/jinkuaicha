-- $1 search, $2 fund_type, $3..6 numeric bounds, $7 category,
-- $8 code, $9 eligible live codes, $10 amount_min, $11 limit, $12 offset, $13 code subset, $14 quote overlay.
-- Preserve the latest row and its date. Never substitute an older trade when
-- the recorded price is a sentinel, or count its stale spread as valid.
WITH checked AS NOT MATERIALIZED (
 SELECT s.code,s.name,s.market,s.fund_type,s.trade_date,s.turnover_rate,s.change_pct,s.amount,s.volume,
        /*optional*/ CASE WHEN close>0 AND close<'Infinity'::numeric THEN close END AS close,
        CASE WHEN nav>0 AND nav<'Infinity'::numeric THEN nav END AS nav,
        CASE WHEN close>0 AND close<'Infinity'::numeric AND nav>0 AND nav<'Infinity'::numeric AND abs(premium_rate)<'Infinity'::numeric THEN premium_rate END AS premium_rate
 FROM fund_snapshot s
), candidates AS MATERIALIZED (
 SELECT s.code,s.name,s.market,s.fund_type,s.trade_date,s.close,s.nav,
        s.premium_rate,s.turnover_rate,s.change_pct,s.amount,s.volume,
        /*optional*/ /*source*/ rt.est_nav AS est_nav,
        (coalesce(rt.price,s.close)-rt.est_nav)/nullif(rt.est_nav,0)*100 AS est_premium_rate /*sort_aum*/
 FROM checked s
 /*overlay*/
 WHERE /*suspension*/ ($1::text IS NULL OR s.code LIKE $1 OR s.name LIKE $1)
 AND ($2::text IS NULL OR s.fund_type=$2)
 AND ($3::text IS NULL OR s.premium_rate >= $3::text::numeric)
 AND ($4::text IS NULL OR s.premium_rate <= $4::text::numeric)
 AND ($5::text IS NULL OR s.amount <= $5::text::numeric)
 AND ($6::text IS NULL OR s.turnover_rate >= $6::text::numeric)
 AND ($7::text IS NULL OR /*membership*/)
 AND ($13::text[] IS NULL OR s.code=ANY($13))
 AND ($8::text IS NULL OR s.code=$8)
 AND ($10::text IS NULL OR greatest(coalesce(s.amount,0),0) >= $10::text::numeric OR s.code=ANY($9::text[]) /*live_amount*/)
), page AS (
 SELECT * FROM candidates ORDER BY /*sort*/ NULLS LAST, code ASC LIMIT $11 OFFSET $12
), enriched AS (
 SELECT s.* /*page_source*/ FROM page s /*page_joins*/
), totals AS (
 SELECT count(*) AS total, jsonb_build_object(
         /*calendar*/ 'premium_count',count(*) FILTER (WHERE premium_rate>0),
         'discount_count',count(*) FILTER (WHERE premium_rate<0),
         'flat_count',count(*) FILTER (WHERE premium_rate=0),
         'valid_count',count(premium_rate),
         'avg_premium_rate',avg(premium_rate),
         'max_premium_rate',max(premium_rate),
         'min_premium_rate',min(premium_rate),
         'total_amount',coalesce(sum(amount),0),
         'up_count',count(*) FILTER (WHERE change_pct>0),
         'down_count',count(*) FILTER (WHERE change_pct<0)
       ) AS kpi FROM candidates
)
SELECT totals.total, totals.kpi,
       CASE WHEN p.code IS NOT NULL THEN to_jsonb(p) ||
         jsonb_build_object('nav_date',nd.nav_date,'rates',r.rates,
           'aum',(SELECT i.aum FROM fund_info i WHERE i.code=p.code),
           'fetched_at',(SELECT f.fetched_at FROM fund_fee f WHERE f.code=p.code)) /*detail*/ END AS item
FROM totals LEFT JOIN enriched p ON true
LEFT JOIN LATERAL (
 SELECT nav_date FROM fund_daily WHERE code=p.code AND nav_date IS NOT NULL
 ORDER BY trade_date DESC LIMIT 1
) nd ON true
LEFT JOIN LATERAL (
 SELECT jsonb_agg(x.premium_rate ORDER BY x.trade_date DESC) AS rates
 FROM (SELECT CASE WHEN close>0 AND close<'Infinity'::numeric AND nav>0 AND nav<'Infinity'::numeric AND abs(premium_rate)<'Infinity'::numeric THEN premium_rate END AS premium_rate,trade_date FROM fund_daily WHERE code=p.code ORDER BY trade_date DESC LIMIT 3) x
) r ON true
ORDER BY p./*sort*/ NULLS LAST,p.code ASC
