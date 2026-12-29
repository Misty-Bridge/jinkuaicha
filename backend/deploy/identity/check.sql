-- psql only. Never selects login, address, verifier or profile values.
\set ON_ERROR_STOP on
BEGIN READ ONLY;
SET LOCAL search_path=pg_catalog;
SET LOCAL lock_timeout='250ms';
SET LOCAL statement_timeout='3s';
SET LOCAL idle_in_transaction_session_timeout='4s';
\ir role-guard.sql
SELECT json_build_object(
    'import_enabled',(SELECT rolcanlogin FROM pg_roles WHERE rolname='jkc_v4_stage'),
    'import_withdrawn',NOT has_schema_privilege('jkc_v4_stage','jkc_identity','USAGE'),
    'api_enabled',(SELECT rolcanlogin FROM pg_roles WHERE rolname='jkc_v4_http'),
    'mail_enabled',(SELECT rolcanlogin FROM pg_roles WHERE rolname='jkc_v4_mail'),
    'import_sealed',EXISTS(SELECT FROM jkc_identity.import_state WHERE singleton AND sealed),
    'schema_tables',(SELECT count(*) FROM pg_class WHERE relnamespace='jkc_identity'::regnamespace AND relkind='r'),
    'application_connections',(SELECT count(*) FROM pg_stat_activity WHERE datname=current_database() AND
        usename IN ('jkc_v4_stage','jkc_v4_http','jkc_v4_mail')));
ROLLBACK;
