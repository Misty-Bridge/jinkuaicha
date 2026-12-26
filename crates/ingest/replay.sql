-- Stage-only. The trusted DDL owner prepares the roster/calendar/slot manifest.
BEGIN;
DO $guard$
BEGIN
 IF current_database()<>'jkc_market_replay' OR inet_server_addr() IS NOT NULL
    OR current_setting('port')<>'55439' OR current_setting('server_version_num')::int NOT BETWEEN 140000 AND 149999
    OR NOT EXISTS(SELECT FROM pg_class c JOIN pg_roles r ON r.oid=c.relowner
        WHERE c.oid='public.fund_snapshot'::regclass AND r.rolname=current_user AND NOT r.rolcanlogin AND NOT r.rolsuper)
    OR EXISTS(SELECT FROM jkc_publish.rounds)
 THEN RAISE EXCEPTION 'not an empty replay stage'; END IF;
END $guard$;
CREATE TABLE jkc_publish.replay_roster (
    code varchar(6) PRIMARY KEY REFERENCES public.fund_info,
    first_day date NOT NULL,
    delisted_on date,
    delisting_ref text,
    CHECK ((delisted_on IS NULL AND delisting_ref IS NULL) OR
        (delisted_on IS NOT NULL AND delisted_on>first_day AND delisting_ref IS NOT NULL AND length(delisting_ref)>0))
);
CREATE TABLE jkc_publish.replay_slots (
    job text CHECK(job IN ('qt','lsjz','day','daily_save')),
    slot timestamp,
    as_of timestamp NOT NULL CHECK(as_of>=slot),
    source_ref text NOT NULL CHECK(source_ref ~ '^public-[0-9]{8}-[0-9]{3}$'),
    expected_count integer NOT NULL CHECK(expected_count BETWEEN 1 AND 2200),
    PRIMARY KEY(job,slot)
);
CREATE TABLE jkc_publish.replay_receipts (
    job text,slot timestamp,source_ref text NOT NULL,as_of timestamp NOT NULL,
    normalized_sha256 bytea NOT NULL CHECK(octet_length(normalized_sha256)=32),
    PRIMARY KEY(job,slot),
    FOREIGN KEY(job,slot) REFERENCES jkc_publish.rounds,
    FOREIGN KEY(job,slot) REFERENCES jkc_publish.replay_slots
);
CREATE VIEW jkc_publish.replay_coverage AS
SELECT c.category,count(*) AS memberships,
 count(*) FILTER(WHERE s.close IS NULL) AS pending_close,
 count(*) FILTER(WHERE s.close IS NOT NULL) AS with_close,
 count(*) FILTER(WHERE s.is_suspended) AS suspended,
 count(*) FILTER(WHERE s.purchase_status='suspended') AS purchase_suspended,
 count(*) FILTER(WHERE s.close IS NOT NULL AND s.nav IS NULL) AS missing_nav,
 count(*) FILTER(WHERE s.close IS NOT NULL AND r.code IS NULL) AS missing_roster,
 count(*) FILTER(WHERE r.delisted_on IS NOT NULL) AS evidenced_delistings
FROM public.fund_category c LEFT JOIN public.fund_snapshot s USING(code)
LEFT JOIN jkc_publish.replay_roster r USING(code)
WHERE c.category IN ('ETF','LOF') GROUP BY c.category;
GRANT SELECT ON jkc_publish.replay_roster,jkc_publish.replay_slots TO jkc_ingest;
GRANT SELECT,INSERT ON jkc_publish.replay_receipts TO jkc_ingest;
COMMIT;
