WITH rules AS MATERIALIZED (
 SELECT a.* FROM jkc_ops.alerts a JOIN jkc_identity.accounts u ON u.id=a.owner_id
 WHERE a.id>$1 AND a.is_active AND u.state='active'
 ORDER BY a.id LIMIT 50
), hits AS (
 SELECT r.id, f.code, f.trade_date
 FROM rules r CROSS JOIN LATERAL (
   SELECT s.code,s.trade_date
   FROM public.fund_snapshot s
   WHERE s.trade_date=(now() AT TIME ZONE 'Asia/Shanghai')::date
     AND (r.last_trade_date IS NULL OR r.last_trade_date<s.trade_date)
     AND (r.fund_code IS NULL OR s.code=r.fund_code)
     AND (
       SELECT CASE r.condition->>'op' WHEN 'and' THEN bool_and(hit) ELSE bool_or(hit) END
       FROM (
         SELECT coalesce(CASE op WHEN '>' THEN x>v WHEN '<' THEN x<v WHEN '>=' THEN x>=v
              WHEN '<=' THEN x<=v WHEN '==' THEN x=v WHEN '!=' THEN x<>v ELSE false END,false) AS hit
         FROM (
           SELECT p->>'op' AS op,(p->>'value')::numeric AS v,
             CASE p->>'field' WHEN 'price' THEN s.close WHEN 'close' THEN s.close
              WHEN 'nav' THEN s.nav WHEN 'premium_rate' THEN s.premium_rate WHEN 'turnover_rate' THEN s.turnover_rate
              WHEN 'change_pct' THEN s.change_pct WHEN 'amount' THEN s.amount WHEN 'volume' THEN s.volume END AS x
           FROM jsonb_array_elements(r.condition->'conditions') p
         ) predicates
       ) checks
     )
   ORDER BY s.code LIMIT 1
 ) f
), triggered AS (
 UPDATE jkc_ops.alerts a SET last_trade_date=h.trade_date,last_triggered_at=now(),matched_code=h.code
 FROM hits h WHERE a.id=h.id AND a.is_active AND (a.last_trade_date IS NULL OR a.last_trade_date<h.trade_date)
 RETURNING a.id
)
SELECT coalesce((SELECT max(id) FROM rules),0)::bigint, count(*) FROM triggered
