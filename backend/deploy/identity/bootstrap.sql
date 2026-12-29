-- Fresh, separate PG14 instance only. No business rows, no LOGIN, no account traffic.
-- The database is pre-created by the operator. Refuse a shared service, previous
-- installation, restored identity data, any network listener or role re-use.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path=pg_catalog;
SET LOCAL lock_timeout='250ms';
SET LOCAL statement_timeout='3s';
DO $guard$
BEGIN
  IF current_database()<>'jkc_identity_v4' OR inet_client_addr() IS NOT NULL
    OR current_setting('listen_addresses')<>'' OR current_setting('server_version_num')::int/10000<>14
    OR pg_is_in_recovery() OR NOT pg_try_advisory_xact_lock(183562,19)
    OR EXISTS(SELECT FROM pg_database WHERE NOT datistemplate AND datname NOT IN ('postgres','jkc_identity_v4'))
    OR EXISTS(SELECT FROM pg_roles WHERE rolname IN ('jkc_v4_owner','jkc_v4_http','jkc_v4_mail','jkc_v4_stage'))
    OR EXISTS(SELECT FROM pg_namespace WHERE nspname NOT LIKE 'pg\_%' AND nspname NOT IN ('public','information_schema'))
    OR EXISTS(SELECT FROM pg_class WHERE relnamespace='public'::regnamespace)
    OR EXISTS(SELECT FROM pg_proc WHERE pronamespace='public'::regnamespace)
    OR EXISTS(SELECT FROM pg_stat_activity WHERE datname=current_database() AND pid<>pg_backend_pid())
  THEN RAISE EXCEPTION 'fresh local identity database required'; END IF;
END $guard$;
CREATE ROLE jkc_v4_owner NOLOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS PASSWORD NULL;
CREATE ROLE jkc_v4_http NOLOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS CONNECTION LIMIT 2 PASSWORD NULL;
CREATE ROLE jkc_v4_stage NOLOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS CONNECTION LIMIT 1 PASSWORD NULL;
CREATE ROLE jkc_v4_mail NOLOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS CONNECTION LIMIT 1 PASSWORD NULL;
COMMENT ON ROLE jkc_v4_owner IS 'jkc:identity:ddl:4';
COMMENT ON ROLE jkc_v4_http IS 'jkc:identity:api:4';
COMMENT ON ROLE jkc_v4_stage IS 'jkc:identity:importer:4';
COMMENT ON ROLE jkc_v4_mail IS 'jkc:identity:mail:4';
-- Only the newly-created empty database is affected. No cluster-wide defaults.
REVOKE ALL ON DATABASE jkc_identity_v4 FROM PUBLIC;
REVOKE ALL ON SCHEMA public FROM PUBLIC;
GRANT CREATE ON DATABASE jkc_identity_v4 TO jkc_v4_owner;
GRANT CONNECT ON DATABASE jkc_identity_v4 TO jkc_v4_http,jkc_v4_mail,jkc_v4_stage;
DO $defaults$
DECLARE
    member text;
BEGIN
    FOREACH member IN ARRAY ARRAY['jkc_v4_http','jkc_v4_mail','jkc_v4_stage'] LOOP
        EXECUTE format('ALTER ROLE %I SET search_path=pg_catalog,jkc_identity',member);
        EXECUTE format('ALTER ROLE %I SET timezone=%L',member,'Asia/Shanghai');
        EXECUTE format('ALTER ROLE %I SET statement_timeout=%L',member,'3s');
        EXECUTE format('ALTER ROLE %I SET lock_timeout=%L',member,'250ms');
        EXECUTE format('ALTER ROLE %I SET idle_in_transaction_session_timeout=%L',member,'4s');
        EXECUTE format('ALTER ROLE %I SET max_parallel_workers_per_gather=0',member);
        EXECUTE format('ALTER ROLE %I SET work_mem=%L',member,'2MB');
        EXECUTE format('ALTER ROLE %I SET default_transaction_read_only=on',member);
    END LOOP;
END $defaults$;
COMMIT;
SET ROLE jkc_v4_owner;
\ir ../../identity/schema.sql
\set api_role jkc_v4_http
\set mail_role jkc_v4_mail
\set import_role jkc_v4_stage
\ir ../../identity/grants.sql
RESET ROLE;
REVOKE CREATE ON DATABASE jkc_identity_v4 FROM jkc_v4_owner;
\ir check.sql
