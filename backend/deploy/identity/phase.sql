-- Only the fresh local v4 cluster. Admin invokes this after stopping the clients.
-- 'open-import' and 'open-api' are mutually exclusive. Retirement is permanent.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL search_path=pg_catalog;
SET LOCAL lock_timeout='250ms';
SET LOCAL statement_timeout='3s';
SET LOCAL idle_in_transaction_session_timeout='4s';
SELECT set_config('jkc_identity.phase', :'phase',true) AS phase_name \gset
DO $sync$
BEGIN
  IF current_database()<>'jkc_identity_v4' OR inet_client_addr() IS NOT NULL
     OR current_setting('listen_addresses')<>'' OR NOT pg_try_advisory_xact_lock(183562,19)
     OR NOT pg_try_advisory_xact_lock(183562,8) THEN
    RAISE EXCEPTION 'identity release locked'; END IF;
  IF EXISTS(SELECT FROM pg_stat_activity WHERE datname=current_database() AND pid<>pg_backend_pid()) THEN
    RAISE EXCEPTION 'drain identity connections first'; END IF;
END $sync$;
-- An expired mail authorization must not prevent closing a previously valid role.
SELECT current_setting('jkc_identity.phase') IN ('hold','hold-mail') AS closing \gset
\if :closing
DO $close_guard$
BEGIN
 IF (SELECT count(*) FROM pg_roles r JOIN
     (VALUES ('jkc_v4_http','jkc:identity:api:4'),('jkc_v4_stage','jkc:identity:importer:4'),
             ('jkc_v4_mail','jkc:identity:mail:4')) AS known(name,tag)
          ON known.name=r.rolname AND known.tag=shobj_description(r.oid,'pg_authid'))<>3
   OR NOT EXISTS(SELECT FROM pg_namespace n JOIN pg_roles o ON o.oid=n.nspowner
         WHERE n.nspname='jkc_identity' AND o.rolname='jkc_v4_owner' AND NOT o.rolcanlogin
           AND shobj_description(o.oid,'pg_authid')='jkc:identity:ddl:4')
   OR EXISTS(SELECT FROM pg_database WHERE NOT datistemplate AND datname NOT IN ('postgres','jkc_identity_v4'))
 THEN RAISE EXCEPTION 'unrecognized identity deployment'; END IF;
END $close_guard$;
\else
\ir role-guard.sql
\endif
DO $transition$
DECLARE
  action text=current_setting('jkc_identity.phase');
  staging boolean=has_schema_privilege('jkc_v4_stage','jkc_identity','USAGE');
  generation_sealed boolean=EXISTS(SELECT FROM jkc_identity.import_state WHERE singleton AND sealed
                              AND revision<>decode(repeat('00',32),'hex'));
  api_on boolean=(SELECT rolcanlogin FROM pg_roles WHERE rolname='jkc_v4_http');
  sender_on boolean=(SELECT rolcanlogin FROM pg_roles WHERE rolname='jkc_v4_mail');
  stage_on boolean=(SELECT rolcanlogin FROM pg_roles WHERE rolname='jkc_v4_stage');
BEGIN
  IF action='hold' THEN
     ALTER ROLE jkc_v4_http NOLOGIN;
     ALTER ROLE jkc_v4_stage NOLOGIN;
     ALTER ROLE jkc_v4_mail NOLOGIN;
     ALTER ROLE jkc_v4_http SET default_transaction_read_only=on;
     ALTER ROLE jkc_v4_stage SET default_transaction_read_only=on;
     ALTER ROLE jkc_v4_mail SET default_transaction_read_only=on;
  ELSIF action='open-import' AND staging AND NOT api_on AND NOT sender_on AND NOT stage_on
       AND NOT EXISTS(SELECT FROM jkc_identity.import_state
          WHERE sealed OR revision=decode(repeat('00',32),'hex')) THEN
     ALTER ROLE jkc_v4_stage SET default_transaction_read_only=off;
     ALTER ROLE jkc_v4_stage LOGIN;
  ELSIF action='retire-import' AND staging AND generation_sealed AND NOT api_on AND NOT sender_on AND NOT stage_on
       AND EXISTS(SELECT FROM jkc_identity.legacy)
       AND NOT EXISTS(SELECT FROM jkc_identity.sessions) THEN
     REVOKE ALL PRIVILEGES ON ALL TABLES IN SCHEMA jkc_identity FROM jkc_v4_stage;
     REVOKE USAGE ON SCHEMA jkc_identity FROM jkc_v4_stage;
     REVOKE CONNECT ON DATABASE jkc_identity_v4 FROM jkc_v4_stage;
  ELSIF action='open-api' AND NOT staging AND generation_sealed AND NOT api_on AND NOT sender_on AND NOT stage_on THEN
     ALTER ROLE jkc_v4_http SET default_transaction_read_only=off;
     ALTER ROLE jkc_v4_http LOGIN;
  ELSIF action='open-mail' AND NOT staging AND generation_sealed AND api_on AND NOT sender_on AND NOT stage_on AND
     EXISTS(SELECT FROM jkc_identity.mail_allowance a WHERE a.singleton AND a.exclusive
       AND a.valid_until>clock_timestamp()
       AND a.daily_attempts>(SELECT coalesce(sum(attempts),0) FROM jkc_identity.mail_budget
                            WHERE day=(clock_timestamp() AT TIME ZONE 'Asia/Shanghai')::date)
       AND a.total_attempts>(SELECT coalesce(sum(attempts),0) FROM jkc_identity.mail_budget)) THEN
     ALTER ROLE jkc_v4_mail SET default_transaction_read_only=off;
     ALTER ROLE jkc_v4_mail LOGIN;
  ELSIF action='hold-mail' AND sender_on THEN
     ALTER ROLE jkc_v4_mail NOLOGIN;
     ALTER ROLE jkc_v4_mail SET default_transaction_read_only=on;
  ELSE
     RAISE EXCEPTION 'identity transition denied';
  END IF;
END $transition$;
\if :closing
-- Check drift only after committing the operator's stop action.
\else
\ir role-guard.sql
\endif
SELECT pg_stat_clear_snapshot();
DO $drain$
BEGIN
  IF EXISTS(SELECT FROM pg_stat_activity WHERE datname=current_database() AND pid<>pg_backend_pid()) THEN
    RAISE EXCEPTION 'unexpected client'; END IF;
END $drain$;
COMMIT;
\ir check.sql
