-- psql -v api_role=... -v mail_role=... -v import_role=...
-- On a dedicated identity DB only. The named, non-owner roles already exist.
-- The importer is a transient role. Revoke it before user traffic starts.
\set ON_ERROR_STOP on
BEGIN;
SET LOCAL lock_timeout='500ms';
SET LOCAL statement_timeout='3s';
SET LOCAL search_path=pg_catalog;
SELECT count(*)=3 AND bool_and(NOT rolsuper AND NOT rolcreaterole AND NOT rolcreatedb
        AND NOT rolreplication AND NOT rolbypassrls AND NOT pg_has_role(oid,
        (SELECT nspowner FROM pg_namespace WHERE nspname='jkc_identity'),'MEMBER')) AS roles_ok
  FROM pg_roles WHERE rolname IN (:'api_role',:'mail_role',:'import_role') \gset
\if :roles_ok
\else
  SELECT 1/0 AS invalid_role_configuration;
\endif

REVOKE ALL ON SCHEMA jkc_identity FROM PUBLIC;
REVOKE ALL ON ALL TABLES IN SCHEMA jkc_identity FROM PUBLIC;
GRANT USAGE ON SCHEMA jkc_identity TO :"api_role",:"mail_role",:"import_role";

-- HTTP routes. Promotion is deliberately excluded. An opt-in administrative
-- service also requires an explicit grant on accounts(role).
GRANT SELECT ON jkc_identity.accounts,jkc_identity.sessions,jkc_identity.enrollment,
 jkc_identity.recovery,jkc_identity.watchlist,jkc_identity.settings,jkc_identity.avatars,
 jkc_identity.account_closures,jkc_identity.throttle,jkc_identity.mail_health TO :"api_role";
GRANT SELECT(sealed) ON jkc_identity.import_state TO :"api_role";
GRANT INSERT(id,email,nickname,password_hash,state),UPDATE(password_hash,nickname,state,avatar_id,last_login)
 ON jkc_identity.accounts TO :"api_role";
GRANT INSERT,DELETE,UPDATE(guard) ON jkc_identity.sessions TO :"api_role";
GRANT INSERT,DELETE ON jkc_identity.watchlist TO :"api_role";
GRANT INSERT,UPDATE,DELETE ON jkc_identity.settings,jkc_identity.avatars,jkc_identity.throttle TO :"api_role";
GRANT INSERT,UPDATE(requested_at,digest,expires_at,attempts,next_attempt,delivery),DELETE
 ON jkc_identity.enrollment,jkc_identity.recovery TO :"api_role";
GRANT INSERT ON jkc_identity.account_closures,jkc_identity.audit TO :"api_role";

-- The sender may only reserve attempts and move the two ticket queues.
-- The constant singleton column permits FOR SHARE without changing any allowance.
GRANT SELECT(singleton,daily_attempts,total_attempts,exclusive,valid_until),
 UPDATE(singleton) ON jkc_identity.mail_allowance TO :"mail_role";
GRANT SELECT,INSERT(day),UPDATE(attempts) ON jkc_identity.mail_budget TO :"mail_role";
GRANT SELECT,INSERT,UPDATE(observed_at),DELETE ON jkc_identity.mail_health TO :"mail_role";
GRANT SELECT(sealed) ON jkc_identity.import_state TO :"mail_role";
GRANT SELECT(id,email,state) ON jkc_identity.accounts TO :"mail_role";
GRANT SELECT,UPDATE(delivery,digest,expires_at,attempts,next_attempt)
 ON jkc_identity.enrollment,jkc_identity.recovery TO :"mail_role";

-- No account or session deletion, role changes, or access to unrelated schemas.
GRANT SELECT ON jkc_identity.accounts,jkc_identity.legacy,jkc_identity.settings,
 jkc_identity.watchlist,jkc_identity.avatars,jkc_identity.import_state TO :"import_role";
GRANT SELECT(account_id) ON jkc_identity.sessions,jkc_identity.account_closures,jkc_identity.recovery TO :"import_role";
GRANT SELECT(requested_at) ON jkc_identity.enrollment TO :"import_role";
GRANT SELECT(recorded_at) ON jkc_identity.audit TO :"import_role";
GRANT SELECT(singleton) ON jkc_identity.mail_health TO :"import_role";
GRANT SELECT(hits) ON jkc_identity.throttle TO :"import_role";
GRANT INSERT(id,email,nickname,password_hash,state,last_login,created_at),
 UPDATE(email,nickname,password_hash,state,last_login,created_at,avatar_id) ON jkc_identity.accounts TO :"import_role";
GRANT INSERT,UPDATE ON jkc_identity.legacy,jkc_identity.import_state TO :"import_role";
GRANT INSERT,DELETE ON jkc_identity.watchlist,jkc_identity.settings,jkc_identity.avatars TO :"import_role";
COMMIT;
