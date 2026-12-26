-- PG14+, standalone. Only public market relations, no identifiers in output.
-- Dates can describe legacy guesses. A quarter end is not proof of provenance.
BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;
SET LOCAL TIME ZONE 'Asia/Shanghai';
SET LOCAL lock_timeout = '500ms';
SET LOCAL statement_timeout = '4s';

-- Counts within each scope are mutually exclusive. Future dates take priority.
-- Extra flag columns retain the intersection with future dates.
WITH raw AS (
  SELECT fund_code, report_date,
         max(report_date) OVER (PARTITION BY fund_code) AS last_date
  FROM fund_asset_map
), flags AS (
  SELECT fund_code,report_date,last_date,
         extract(day FROM report_date)=1 AS month_start,
         extract(day FROM report_date)=1 AND extract(month FROM report_date) IN (3,6,9) AS legacy_first,
         (extract(month FROM report_date),extract(day FROM report_date))
            IN ((3,31),(6,30),(9,30),(12,31)) AS quarter_end
  FROM raw
), classified AS (
  SELECT *,CASE
       WHEN report_date IS NULL THEN 'missing_date'
       WHEN NOT isfinite(report_date) THEN 'invalid_date'
       WHEN report_date>current_date THEN 'future'
       WHEN month_start THEN 'month_start'
       WHEN quarter_end THEN 'quarter_end'
       ELSE 'other' END AS bucket
  FROM flags
), scopes(scope) AS (VALUES ('all_rows'),('latest_per_fund')),
buckets(bucket) AS (VALUES ('missing_date'),('invalid_date'),('future'),('month_start'),('quarter_end'),('other'))
SELECT current_date AS as_of, s.scope, b.bucket,
       count(c.bucket) AS mapping_rows, count(DISTINCT c.fund_code) AS fund_count,
       count(*) FILTER (WHERE c.month_start) AS month_start_rows,
       count(*) FILTER (WHERE c.legacy_first) AS mar_jun_sep_first_rows,
       count(*) FILTER (WHERE c.quarter_end) AS quarter_end_rows
FROM scopes s CROSS JOIN buckets b
LEFT JOIN classified c ON c.bucket=b.bucket AND
 (s.scope='all_rows' OR c.report_date IS NOT DISTINCT FROM c.last_date)
GROUP BY s.scope,b.bucket ORDER BY s.scope,b.bucket;

-- A missing mapping row is not the same as an existing row with a null date.
-- The historical schema may require a non-null mapping date.
WITH latest AS (
  SELECT fund_code,max(report_date) AS last_date FROM fund_asset_map GROUP BY fund_code
)
SELECT count(*) AS snapshot_rows,
       count(*) FILTER (WHERE l.fund_code IS NULL) AS no_mapping,
       count(*) FILTER (WHERE l.fund_code IS NOT NULL AND l.last_date IS NULL) AS mapping_without_date,
       count(*) FILTER (WHERE h.code IS NULL) AS no_holdings_row,
       count(*) FILTER (WHERE h.code IS NOT NULL AND h.report_date IS NULL) AS holdings_date_missing,
       count(*) FILTER (WHERE l.last_date IS NOT NULL AND h.report_date IS NULL) AS dated_map_without_report,
       count(*) FILTER (WHERE l.last_date IS NOT NULL AND h.report_date IS NOT NULL
                         AND l.last_date<>h.report_date) AS different_dates
FROM fund_snapshot s
LEFT JOIN latest l ON l.fund_code=s.code
LEFT JOIN fund_holdings h ON h.code=s.code;
ROLLBACK;
