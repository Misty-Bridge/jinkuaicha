SELECT current_user='jkc_identity' AND current_database()='jkc_identity'
 AND current_user=session_user
 AND NOT (rolsuper OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls)
 AND NOT has_database_privilege(current_database(),'CREATE')
 AND NOT has_schema_privilege('jkc_identity','CREATE')
 AND has_schema_privilege('jkc_identity','USAGE')
 AND to_regclass('public.fund_info') IS NULL
 AND to_regclass('public.fund_snapshot') IS NULL
 AND to_regclass('public.fund_daily') IS NULL
 AND NOT has_any_column_privilege('jkc_identity.legacy','SELECT')
 AND NOT has_any_column_privilege('jkc_identity.accounts','INSERT')
 AND NOT has_column_privilege('jkc_identity.accounts','role','UPDATE')
 AND NOT has_column_privilege('jkc_identity.accounts','state','UPDATE')
 AND NOT has_table_privilege('jkc_identity.accounts','DELETE')
 AND has_column_privilege('jkc_identity.accounts','password_hash','UPDATE')
 AND has_column_privilege('jkc_identity.accounts','last_login','UPDATE')
 AND NOT EXISTS (
    SELECT FROM (VALUES
      ('accounts','id'),('accounts','email'),('accounts','nickname'),('accounts','password_hash'),
      ('accounts','state'),('accounts','role'),('accounts','avatar_id'),
      ('sessions','digest'),('sessions','account_id'),('sessions','expires_at'),
      ('watchlist','account_id'),('watchlist','fund_code'),('watchlist','added_at'),
      ('settings','account_id'),('settings','prefs')
    ) AS required(tab,col)
    WHERE NOT has_column_privilege('jkc_identity.'||tab,col,'SELECT')
       OR (tab<>'accounts' AND col<>'added_at' AND NOT has_column_privilege('jkc_identity.'||tab,col,'INSERT'))
 )
 AND has_table_privilege('jkc_identity.sessions','DELETE')
 AND has_table_privilege('jkc_identity.watchlist','DELETE')
 AND has_column_privilege('jkc_identity.settings','prefs','UPDATE')
 FROM pg_roles WHERE rolname=current_user
