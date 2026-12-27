-- Natural yesterday only. Reject pre-close quotes as a closing price.
WITH incoming AS (
 SELECT f.code,
    (b.data->>'open')::numeric AS open,(b.data->>'high')::numeric AS high,
    (b.data->>'low')::numeric AS low,
    coalesce(b.data->>'close',q.data->>'price')::numeric AS close,
    (CASE WHEN b.code IS NULL THEN q.data ELSE b.data END->>'volume')::bigint AS volume,
    CASE WHEN b.data->>'estimated'='false' THEN (b.data->>'amount')::numeric
         WHEN q.data->>'estimated'='false' AND (b.code IS NULL OR
             ((b.data->>'close')::numeric=(q.data->>'price')::numeric AND
              (b.data->>'volume')::bigint=(q.data->>'volume')::bigint)) THEN (q.data->>'amount')::numeric END AS amount,
    CASE WHEN b.code IS NULL OR
             ((b.data->>'close')::numeric=(q.data->>'price')::numeric AND
              (b.data->>'volume')::bigint=(q.data->>'volume')::bigint)
         THEN (q.data->>'turnover_rate')::numeric END AS turnover_rate,
    CASE WHEN b.data ? 'replay_ref' THEN 'public_day'
         WHEN b.code IS NULL AND q.data ? 'replay_ref' THEN 'public_qt'
         WHEN b.code IS NULL THEN 'tencent' ELSE 'tencent_kline' END AS source,
    CASE WHEN n.data ? 'replay_ref' THEN 'public_nav' ELSE 'lsjz' END AS nav_origin,
    n.day AS nav_date,(n.data->>'nav')::numeric AS nav, prev.close AS previous
 FROM fund_info f
 LEFT JOIN ingest_point b ON b.code=f.code AND b.kind='day' AND b.day=$1
 LEFT JOIN ingest_point q ON q.code=f.code AND q.kind='qt' AND q.day=$1 AND q.observed::date=$1 AND q.observed::time >= time '15:00'
 LEFT JOIN LATERAL (SELECT day,data FROM ingest_point WHERE code=f.code AND kind='lsjz'
    AND day<=$1 AND (data->>'nav')::numeric>0 AND (data->>'nav')::numeric<'Infinity'::numeric ORDER BY day DESC LIMIT 1) n ON true
 LEFT JOIN LATERAL (SELECT close FROM fund_daily WHERE code=f.code AND trade_date<$1
    AND close>0 ORDER BY trade_date DESC LIMIT 1) prev ON true
 WHERE f.code=ANY($2) AND (b.code IS NOT NULL OR q.code IS NOT NULL)
), prices AS (
 SELECT i.code,i.open,i.high,i.low,i.close,i.volume,i.amount,i.turnover_rate,i.source,i.previous,
        CASE WHEN keep.old THEN d.nav ELSE i.nav END AS nav,
        CASE WHEN keep.old THEN d.nav_date ELSE i.nav_date END AS nav_date,
        CASE WHEN keep.old THEN d.nav_source ELSE i.nav_origin END AS nav_origin
 FROM incoming i
 LEFT JOIN fund_daily d ON d.code=i.code AND d.trade_date=$1
 CROSS JOIN LATERAL (SELECT d.nav_type='confirmed' AND d.nav>0 AND d.nav<'Infinity'::numeric AND d.nav_date<=$1
     AND (i.nav IS NULL OR d.nav_date>=i.nav_date) AS old) keep
 WHERE i.close>0 AND i.close<'Infinity'::numeric
   AND i.volume>=0 AND (i.amount IS NULL OR (i.amount>=0 AND i.amount<'Infinity'::numeric))
)
INSERT INTO fund_daily AS d(code,trade_date,open,high,low,close,volume,amount,turnover_rate,
    data_source,nav_date,nav,nav_source,premium_rate,change_pct,suspension_status)
SELECT code,$1,open,high,low,close,volume,amount,turnover_rate,source,nav_date,nav,
    CASE WHEN nav IS NOT NULL THEN nav_origin END,
    round((close-nav)*100/nullif(nav,0),4),round((close-previous)*100/previous,4),CASE WHEN volume>0 THEN 'trading' ELSE 'unknown' END
FROM prices
ON CONFLICT(code,trade_date) DO UPDATE SET nav_type='confirmed',
    (open,high,low,close,volume,amount,turnover_rate,data_source,nav_date,nav,nav_source,premium_rate,change_pct,suspension_status,updated_at)=
    (excluded.open,excluded.high,excluded.low,excluded.close,excluded.volume,excluded.amount,excluded.turnover_rate,
    excluded.data_source,excluded.nav_date,excluded.nav,excluded.nav_source,excluded.premium_rate,excluded.change_pct,excluded.suspension_status,now())
-- Do not downgrade a verified row to a quote, mix sources across OHLC,
-- erase known fields, or replace an independent close during routine ingestion.
WHERE (d.close IS NULL OR d.close<=0 OR
       (d.data_source=excluded.data_source OR
        (d.data_source IN ('tencent','public_qt') AND excluded.data_source IN ('tencent_kline','public_day'))))
 AND (d.open IS NULL OR excluded.open IS NOT NULL)
 AND (d.high IS NULL OR excluded.high IS NOT NULL)
 AND (d.low IS NULL OR excluded.low IS NOT NULL)
 AND (d.volume IS NULL OR excluded.volume IS NOT NULL)
 AND (d.amount IS NULL OR excluded.amount IS NOT NULL)
 AND (d.turnover_rate IS NULL OR excluded.turnover_rate IS NOT NULL)
 AND (d.suspension_status IS DISTINCT FROM 'suspended' OR excluded.suspension_status='suspended')
 AND (d.nav_date IS NULL OR excluded.nav_date>=d.nav_date)
 AND (d.nav_type IS DISTINCT FROM 'confirmed' OR (d.open,d.high,d.low,d.close,d.volume,d.amount,d.turnover_rate,d.data_source,d.nav_date,d.nav,d.nav_source,d.premium_rate,d.change_pct,d.suspension_status)
IS DISTINCT FROM (excluded.open,excluded.high,excluded.low,excluded.close,excluded.volume,excluded.amount,
    excluded.turnover_rate,excluded.data_source,excluded.nav_date,excluded.nav,excluded.nav_source,excluded.premium_rate,excluded.change_pct,excluded.suspension_status))
