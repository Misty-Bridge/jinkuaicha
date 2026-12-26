-- Only run after confirming the worker and intraday tables in reconcile.sql.
BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;
SET LOCAL statement_timeout = '4s';
SET LOCAL lock_timeout = '500ms';
SET LOCAL TIME ZONE 'Asia/Shanghai';
WITH samples AS (
 SELECT s.nav,q.observed,q.data->>'suspension_status' AS live_status,
        q.data->>'price' AS price,coalesce(t.is_trading,false) AS trading,
        e.snapshot_time,e.nav AS base,e.est_nav,e.est_change_pct,o.nav AS initial_nav
 FROM fund_snapshot s LEFT JOIN trade_calendar t ON t.trade_date=current_date
 LEFT JOIN ingest_point q ON q.code=s.code AND q.kind='qt' AND q.day=current_date
 LEFT JOIN LATERAL (SELECT snapshot_time,nav,est_nav,est_change_pct FROM fund_est_verified
     WHERE code=s.code AND trade_date=current_date AND snapshot_time<=now()
     ORDER BY snapshot_time DESC LIMIT 1) e ON true
 LEFT JOIN LATERAL (SELECT nav FROM fund_est_verified WHERE code=s.code AND trade_date=current_date
     ORDER BY snapshot_time LIMIT 1) o ON true
), eligibility AS (
 SELECT *,trading AND observed::date=current_date AND observed<=localtimestamp
    AND observed>localtimestamp-interval '360 seconds' AND price::numeric>0 AS price_ok,
    trading AND snapshot_time::date=current_date AND snapshot_time>now()-interval '360 seconds'
    AND base=initial_nav AND base=nav AND base>0 AND est_nav>0
    AND (abs(est_change_pct)>=1e-9 OR abs(est_nav-base)>1e-9) AS estimate_ok
 FROM samples
)
SELECT now() AS checked_at,count(*) AS snapshot_rows,bool_or(trading) AS trading_day,
 count(observed) AS observed_today,max(observed) AS last_observed,
 count(*) FILTER(WHERE observed>localtimestamp) AS future_price,
 count(*) FILTER(WHERE price_ok) AS qualified_price,
 count(*) FILTER(WHERE price_ok AND live_status='suspended') AS realtime_halted,
 max(snapshot_time) AS last_estimate,count(snapshot_time) AS estimates_today,
 count(*) FILTER(WHERE estimate_ok) AS estimate_before_portfolio_guard,
 count(*) FILTER(WHERE snapshot_time IS NOT NULL AND base IS DISTINCT FROM nav) AS changed_base
FROM eligibility;
SELECT count(*) AS latest_jobs,max(checked_at) AS last_check,
       count(*) FILTER(WHERE checked_at<now()-interval '1 day') AS not_checked_24h
FROM ingest_health;
ROLLBACK;
