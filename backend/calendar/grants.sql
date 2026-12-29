\set ON_ERROR_STOP 1
-- Administrator-supplied existing NOINHERIT role. No user data, no DDL,
-- no UPDATE, DELETE, TRUNCATE or authority to change published calendars.
BEGIN;
SET LOCAL lock_timeout='250ms';
SET LOCAL statement_timeout='2s';
SET LOCAL search_path=pg_catalog,public;
SELECT set_config('jkc.calendar_role', :'calendar', true) AS target \gset
DO $guard$
DECLARE
    target text := current_setting('jkc.calendar_role');
BEGIN
    IF target=current_user OR NOT EXISTS(
        SELECT FROM pg_roles WHERE rolname=target AND NOT rolsuper AND NOT rolcreaterole
           AND NOT rolbypassrls AND NOT rolreplication AND NOT rolcreatedb AND NOT rolinherit
    ) OR EXISTS(
        SELECT FROM pg_database d WHERE d.datname=current_database() AND pg_has_role(target,d.datdba,'MEMBER')
    ) OR EXISTS(
        SELECT FROM pg_auth_members m JOIN pg_roles r ON r.oid=m.member WHERE r.rolname=target
    ) OR has_schema_privilege(target,'public','CREATE') OR EXISTS(
        SELECT FROM pg_class c WHERE c.relnamespace='public'::regnamespace
                 AND c.relkind IN ('r','p','m','v') AND (
                      pg_has_role(target,c.relowner,'MEMBER')
                      OR has_any_column_privilege(target,c.oid,'UPDATE')
                      OR has_table_privilege(target,c.oid,'DELETE,TRIGGER,TRUNCATE')
                      OR (c.relname NOT IN ('trade_calendar','jkc_calendar_release','jkc_calendar_probe')
                          AND has_any_column_privilege(target,c.oid,'INSERT')))
    ) THEN
        RAISE EXCEPTION 'restricted dedicated calendar role required';
    END IF;
END $guard$;
GRANT USAGE ON SCHEMA public TO :"calendar";
GRANT SELECT(trade_date,is_trading),INSERT(trade_date,is_trading) ON public.trade_calendar TO :"calendar";
GRANT SELECT(trade_date) ON public.archive_daily TO :"calendar";
SELECT to_regclass('public.jkc_archive_revision') IS NOT NULL AS has_revisions \gset
\if :has_revisions
GRANT SELECT(trade_date) ON public.jkc_archive_revision TO :"calendar";
\endif
GRANT SELECT,INSERT ON public.jkc_calendar_release,public.jkc_calendar_probe TO :"calendar";
COMMIT;
