-- Minimal preflight can run by itself, through the first ROLLBACK.
-- Only catalogs and privileges. No row data or connection identity.
BEGIN READ ONLY;
SET LOCAL statement_timeout='2s';
SET LOCAL lock_timeout='500ms';
SELECT current_setting('server_version_num')::int/10000 AS pg_major,
       current_setting('transaction_read_only') AS read_only;
WITH targets(rel) AS (VALUES
 ('fund_snapshot'),('fund_info'),('fund_category'),('fund_daily'),('fund_fee'),('fund_holdings'),
 ('trade_calendar'),('fund_est_nav'),('fund_est_verified'),('fund_asset_map'),('asset_master'),('asset_daily'),
 ('ingest_point'),('ingest_health'),('ingest_task'))
SELECT rel,c.relkind AS kind,
       has_table_privilege(c.oid,'SELECT') AS readable,
       has_table_privilege(c.oid,'INSERT,UPDATE,DELETE,TRUNCATE') AS any_dml,
       (SELECT count(*) FROM pg_index i WHERE i.indrelid=c.oid
         AND i.indisvalid AND i.indisunique AND i.indpred IS NULL) AS unique_indexes
FROM targets LEFT JOIN pg_class c ON c.oid=to_regclass(rel)
ORDER BY rel;
ROLLBACK;

-- PostgreSQL 14+. Run independently on each side as a read-only role.
-- Reads public market relations only. No account, identifier or row-level output.
BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;
SET LOCAL statement_timeout = '4s';
SET LOCAL lock_timeout = '500ms';
SET LOCAL TIME ZONE 'Asia/Shanghai';

SELECT now() AS checked_at,current_setting('transaction_read_only') AS read_only,
       (SELECT max(trade_date) FROM trade_calendar WHERE is_trading AND trade_date<=current_date) AS calendar_latest,
       count(*) AS snapshot_rows,count(DISTINCT code) AS snapshot_codes,
       max(trade_date) AS snapshot_latest,
       (SELECT count(*) FROM (SELECT code FROM fund_category WHERE category IN ('LOF','ETF')
          GROUP BY code HAVING count(DISTINCT category)=2) overlap_set) AS dual_membership
FROM fund_snapshot;

-- Optional source availability and type differences, with no application data.
WITH required(rel,col) AS (VALUES
 ('fund_snapshot','is_suspended'),('fund_snapshot','suspension_status'),
 ('fund_snapshot','purchase_status'),('fund_snapshot','float_share'),
 ('fund_daily','suspension_status'),('fund_daily','nav_date'),
 ('fund_fee','fetched_at'),('fund_est_nav','snapshot_time'),
 ('fund_holdings','report_date'),('ingest_point','observed'),
 ('ingest_health','checked_at'),('ingest_task','slot'))
SELECT rel,col,format_type(a.atttypid,a.atttypmod) AS actual_type
FROM required LEFT JOIN pg_attribute a ON a.attrelid=to_regclass(rel) AND a.attname=col
AND a.attnum>0 AND NOT a.attisdropped ORDER BY rel,col;

-- Legacy browser order: API page -> non-null premium -> not suspended
-- -> can_purchase !== false. Unknown purchase status remains visible.
WITH boards(board,legacy_cap) AS (VALUES ('LOF',600),('ETF',2400)),
members AS (SELECT DISTINCT category,code FROM fund_category WHERE category IN ('LOF','ETF')),
rows AS (
 SELECT b.board,b.legacy_cap,m.code AS member,s.code AS present,
        s.trade_date,s.close,s.nav,s.premium_rate,
        coalesce((to_jsonb(s)->>'is_suspended')::boolean,
          to_jsonb(s)->>'suspension_status'='suspended',false) AS halted,
        coalesce(to_jsonb(s)->>'purchase_status'='suspended',false) AS blocked,
        to_jsonb(s)->>'purchase_status' IS DISTINCT FROM f.purchase_status AS fee_drift,
        s.premium_rate IS NOT NULL OR (s.close IS NOT NULL AND s.nav>0) AS has_rate,
        row_number() OVER(PARTITION BY b.board ORDER BY s.amount DESC NULLS LAST,s.code ASC) AS rn
 FROM boards b LEFT JOIN members m ON m.category=b.board
 LEFT JOIN fund_snapshot s ON s.code=m.code LEFT JOIN fund_fee f ON f.code=s.code
), stages AS (
 SELECT *,present IS NOT NULL AND rn<=legacy_cap AS in_page FROM rows
)
SELECT board,count(DISTINCT member) AS category_members,
       count(present) AS api_total,
       count(*) FILTER(WHERE member IS NOT NULL AND present IS NULL) AS missing_snapshot,
       count(*) FILTER(WHERE in_page) AS legacy_page,
       count(*) FILTER(WHERE in_page AND has_rate) AS with_rate,
       count(*) FILTER(WHERE in_page AND has_rate AND NOT halted) AS after_suspension,
       count(*) FILTER(WHERE in_page AND has_rate AND NOT halted AND NOT blocked) AS legacy_default,
       count(*) FILTER(WHERE present IS NOT NULL AND NOT halted) AS new_hide_suspended,
       count(*) FILTER(WHERE present IS NOT NULL AND fee_drift) AS fee_status_drift,
       count(*) FILTER(WHERE present IS NOT NULL AND close IS NULL) AS missing_close,
       count(*) FILTER(WHERE present IS NOT NULL AND (nav IS NULL OR nav<=0)) AS missing_nav,
       max(trade_date) AS latest_close
FROM stages GROUP BY board ORDER BY board;

-- Bounded per-code lookups, no global scan of the history or estimate tables.
SELECT count(*) AS snapshot_rows,
       count(*) FILTER(WHERE d.trade_date IS DISTINCT FROM s.trade_date
        OR d.close IS DISTINCT FROM s.close OR d.nav IS DISTINCT FROM s.nav) AS snapshot_diff,
       count(*) FILTER(WHERE d.nav_date>d.trade_date) AS nav_after_close,
       count(*) FILTER(WHERE d.nav_date<d.trade_date) AS prior_nav,
       count(*) FILTER(WHERE d.nav_date IS NULL) AS missing_nav_date,
       count(*) FILTER(WHERE d.nav>0 AND d.premium_rate IS NOT NULL AND
           abs(d.premium_rate-(d.close-d.nav)*100/nullif(d.nav,0))>0.00005) AS premium_diff,
       count(*) FILTER(WHERE h.report_date IS NULL) AS missing_report,
       count(*) FILTER(WHERE h.report_date<current_date-200) AS old_report,
       max(f.fetched_at) AS latest_fee
FROM fund_snapshot s
LEFT JOIN LATERAL (SELECT trade_date,close,nav,nav_date,premium_rate FROM fund_daily
    WHERE code=s.code AND close IS NOT NULL ORDER BY trade_date DESC LIMIT 1) d ON true
LEFT JOIN fund_holdings h ON h.code=s.code LEFT JOIN fund_fee f ON f.code=s.code;
ROLLBACK;
