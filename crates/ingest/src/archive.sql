-- Natural yesterday only. Reject pre-close quotes as a closing price.
WITH prices AS (
 SELECT f.code,
    (b.data->>'open')::numeric AS open,(b.data->>'high')::numeric AS high,
    (b.data->>'low')::numeric AS low,
    coalesce(b.data->>'close',q.data->>'price')::numeric AS close,
    coalesce(b.data->>'volume',q.data->>'volume')::bigint AS volume,
    coalesce(b.data->>'amount',q.data->>'amount')::numeric AS amount,
    (q.data->>'turnover_rate')::numeric AS turnover_rate,
    CASE WHEN b.data ? 'replay_ref' THEN 'public_day'
         WHEN b.code IS NULL AND q.data ? 'replay_ref' THEN 'public_qt'
         WHEN b.code IS NULL THEN 'tencent' ELSE 'tencent_kline' END AS source,
    CASE WHEN n.data ? 'replay_ref' THEN 'public_nav' ELSE 'lsjz' END AS nav_origin,
    n.day AS nav_date,(n.data->>'nav')::numeric AS nav, prev.close AS previous
 FROM fund_info f
 LEFT JOIN ingest_point b ON b.code=f.code AND b.kind='day' AND b.day=$1
 LEFT JOIN ingest_point q ON q.code=f.code AND q.kind='qt' AND q.day=$1 AND q.observed::time >= time '15:00'
 LEFT JOIN LATERAL (SELECT day,data FROM ingest_point WHERE code=f.code AND kind='lsjz'
    AND day<=$1 ORDER BY day DESC LIMIT 1) n ON true
 LEFT JOIN LATERAL (SELECT close FROM fund_daily WHERE code=f.code AND trade_date<$1
    AND close>0 ORDER BY trade_date DESC LIMIT 1) prev ON true
 WHERE f.code=ANY($2) AND (b.code IS NOT NULL OR q.code IS NOT NULL)
)
INSERT INTO fund_daily AS d(code,trade_date,open,high,low,close,volume,amount,turnover_rate,
    data_source,nav_date,nav,nav_source,premium_rate,change_pct,suspension_status)
SELECT code,$1,open,high,low,close,volume,amount,turnover_rate,source,nav_date,nav,
    CASE WHEN nav IS NOT NULL THEN nav_origin END,
    round((close-nav)*100/nav,4),round((close-previous)*100/previous,4),CASE WHEN volume>0 THEN 'trading' ELSE 'suspended' END
FROM prices
ON CONFLICT(code,trade_date) DO UPDATE SET
    (open,high,low,close,volume,amount,turnover_rate,data_source,nav_date,nav,nav_source,premium_rate,change_pct,suspension_status,updated_at)=
    (excluded.open,excluded.high,excluded.low,excluded.close,excluded.volume,excluded.amount,excluded.turnover_rate,
    excluded.data_source,excluded.nav_date,excluded.nav,excluded.nav_source,excluded.premium_rate,excluded.change_pct,excluded.suspension_status,now())
WHERE (d.open,d.high,d.low,d.close,d.volume,d.amount,d.turnover_rate,d.data_source,d.nav_date,d.nav,d.nav_source,d.premium_rate,d.change_pct,d.suspension_status)
IS DISTINCT FROM (excluded.open,excluded.high,excluded.low,excluded.close,excluded.volume,excluded.amount,
    excluded.turnover_rate,excluded.data_source,excluded.nav_date,excluded.nav,excluded.nav_source,excluded.premium_rate,excluded.change_pct,excluded.suspension_status)
