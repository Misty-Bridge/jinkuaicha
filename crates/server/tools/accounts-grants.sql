-- For a new, isolated identity database after 0001/0002/0003. Owner executes once.
-- No role membership. Require peer mappings and database CONNECT allowlisting separately.
GRANT USAGE ON SCHEMA jkc_identity TO jkc_accounts;
GRANT SELECT(id,email,nickname,role,avatar_id,state,password_hash),
 UPDATE(password_hash,last_login,nickname,avatar_id,state) ON jkc_identity.accounts TO jkc_accounts;
-- The close-account transaction locks the session row with FOR UPDATE.
GRANT SELECT(digest,account_id,expires_at),INSERT(digest,account_id,expires_at),
 UPDATE(expires_at),DELETE ON jkc_identity.sessions TO jkc_accounts;
GRANT SELECT(account_id,fund_code,added_at),INSERT(account_id,fund_code),DELETE ON jkc_identity.watchlist TO jkc_accounts;
GRANT SELECT(account_id,prefs),INSERT(account_id,prefs),UPDATE(prefs) ON jkc_identity.settings TO jkc_accounts;
GRANT SELECT(account_id),DELETE ON jkc_identity.recovery TO jkc_accounts;
GRANT SELECT(account_id),INSERT(account_id,avatar_id) ON jkc_identity.account_closures TO jkc_accounts;
GRANT INSERT(event_id,actor_id,target_id,action,previous_role,previous_state,resulting_role,resulting_state,revoked_sessions)
 ON jkc_identity.audit TO jkc_accounts;
