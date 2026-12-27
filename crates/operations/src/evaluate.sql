WITH rules AS MATERIALIZED (
 SELECT a.* FROM jkc_ops.alerts a JOIN jkc_identity.accounts u ON u.id=a.owner_id
 WHERE a.id>$1 AND a.is_active AND u.state='active'
 ORDER BY a.id LIMIT 50
), inputs AS MATERIALIZED (
 /*begin-source*/
 SELECT s.code,s.trade_date,s.close,s.nav,s.premium_rate,s.turnover_rate,s.change_pct,s.amount,s.volume,
   d.nav_date,d.nav_type
 FROM public.fund_snapshot s
 LEFT JOIN public.fund_daily d ON d.code=s.code AND d.trade_date=s.trade_date AND d.nav=s.nav AND d.close=s.close
 /*end-source*/
), candidates AS MATERIALIZED (
 SELECT r.id,r.updated_at,f.code,f.trade_date,f.hit
 FROM rules r LEFT JOIN LATERAL (
   SELECT s.code,s.trade_date,checks.hit
   FROM inputs s
   CROSS JOIN LATERAL (
     SELECT CASE r.condition->>'op'
       WHEN 'and' THEN CASE WHEN bool_or(NOT test) THEN false WHEN count(test)=count(*) THEN true END
       ELSE CASE WHEN bool_or(test) THEN true WHEN count(test)=count(*) THEN false END
     END AS hit
     FROM (
       SELECT CASE WHEN abs(x)<'Infinity'::numeric THEN CASE op
          WHEN '>' THEN x>v WHEN '<' THEN x<v WHEN '>=' THEN x>=v
          WHEN '<=' THEN x<=v WHEN '==' THEN x=v WHEN '!=' THEN x<>v END END AS test
       FROM (
         SELECT p->>'op' AS op,(p->>'value')::numeric AS v,
           CASE p->>'field' WHEN 'price' THEN s.close WHEN 'close' THEN s.close
            WHEN 'nav' THEN CASE WHEN s.nav>0 AND s.nav_date=s.trade_date AND s.nav_type='confirmed' THEN s.nav END
            WHEN 'premium_rate' THEN CASE WHEN s.nav_date=s.trade_date AND s.nav_type='confirmed'
              AND s.nav>0 AND s.nav<'Infinity'::numeric AND abs(s.premium_rate)<'Infinity'::numeric
              AND s.premium_rate=round((s.close-s.nav)*100/nullif(s.nav,0),4)
              THEN s.premium_rate END
            WHEN 'turnover_rate' THEN s.turnover_rate WHEN 'change_pct' THEN s.change_pct
            WHEN 'amount' THEN s.amount WHEN 'volume' THEN s.volume END AS x
         FROM jsonb_array_elements(r.condition->'conditions') p
       ) predicates
     ) tests
   ) checks
   WHERE s.close>0 AND s.close<'Infinity'::numeric
     AND (s.trade_date=(now() AT TIME ZONE 'Asia/Shanghai')::date OR
          (s.trade_date=(now() AT TIME ZONE 'Asia/Shanghai')::date-1 AND (now() AT TIME ZONE 'Asia/Shanghai')::time BETWEEN time '08:30' AND time '11:59:59.999999'
           AND (r.updated_at AT TIME ZONE 'Asia/Shanghai')::date<=s.trade_date))
     AND (r.fund_code IS NULL OR s.code=r.fund_code)
     AND (r.last_trade_date IS NULL OR r.last_trade_date<s.trade_date)
   ORDER BY checks.hit DESC NULLS LAST,s.trade_date DESC,s.code LIMIT 1
 ) f ON true
 WHERE r.last_trade_date IS NULL OR r.last_trade_date<(now() AT TIME ZONE 'Asia/Shanghai')::date
), triggered AS (
 UPDATE jkc_ops.alerts a SET last_trade_date=h.trade_date,last_triggered_at=now(),matched_code=h.code
 FROM candidates h WHERE a.id=h.id AND h.hit AND a.updated_at=h.updated_at AND a.is_active
   AND (a.last_trade_date IS NULL OR a.last_trade_date<h.trade_date)
 RETURNING a.id
)
SELECT coalesce((SELECT max(id) FROM rules),0)::bigint,
 (SELECT count(*) FROM triggered),count(*) FILTER(WHERE hit IS NULL),count(*) FILTER(WHERE NOT hit)
FROM candidates
