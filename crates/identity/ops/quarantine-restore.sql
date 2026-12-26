-- EXCLUSIVELY on an offline, disposable restore candidate. Bind its expected
-- database name. Do not open traffic until all post-snapshot changes reconcile.
WITH allowed AS (
 SELECT 1 WHERE current_database()=$1::text AND current_user='jkc_restore'
 AND current_database() NOT IN ('postgres','template0','template1','jkc_identity')
), expired AS (
 DELETE FROM jkc_identity.sessions USING allowed RETURNING 1
), recovery AS (
 DELETE FROM jkc_identity.recovery USING allowed RETURNING 1
), enrollment AS (
 DELETE FROM jkc_identity.enrollment USING allowed RETURNING 1
)
SELECT EXISTS(SELECT FROM allowed), (SELECT count(*) FROM expired),
 (SELECT count(*) FROM recovery), (SELECT count(*) FROM enrollment);
