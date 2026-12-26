SELECT current_user=session_user
 AND current_setting('transaction_read_only')='on'
 AND NOT (rolsuper OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls)
 AND NOT has_database_privilege(current_database(),'CREATE')
 AND NOT has_schema_privilege('public','CREATE')
 AND has_schema_privilege('public','USAGE')
 AND NOT EXISTS (SELECT FROM pg_namespace WHERE nspname='jkc_identity')
 AND NOT EXISTS (
   SELECT FROM unnest(ARRAY['fund_snapshot','fund_info','fund_daily','fund_fee','fund_holdings',
     'fund_category','asset_master','asset_daily','fund_asset_map','trade_calendar']) AS t(tab)
   WHERE NOT has_table_privilege('public.'||tab,'SELECT')
 )
 AND NOT coalesce(has_any_column_privilege(to_regclass('public.fund_est_nav'),'SELECT'),false)
 AND NOT coalesce(has_any_column_privilege(to_regclass('public.fund_est_evidence'),'SELECT'),false)
 AND (NOT coalesce(has_table_privilege(to_regclass('public.fund_est_verified'),'SELECT'),false)
   OR EXISTS (SELECT FROM pg_class v WHERE v.oid=to_regclass('public.fund_est_verified')
      AND v.relkind='v' AND (SELECT count(*) FROM pg_attribute a WHERE a.attrelid=v.oid
        AND a.attnum>0 AND NOT a.attisdropped AND a.attname IN
        ('code','trade_date','snapshot_time','est_nav','est_change_pct','holdings_contrib','index_contrib','coverage','nav'))=9))
 AND NOT EXISTS (
   SELECT FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace
   WHERE n.nspname NOT IN ('information_schema','pg_catalog') AND c.relkind IN ('r','p','m','v','f')
     AND ((c.relname ~ '^(users?|accounts?|sessions?|profiles?|watchlist|settings|fund_favorites|legacy|recovery|enrollment)(_|$)' AND has_any_column_privilege(c.oid,'SELECT'))
          OR pg_has_role(c.relowner,'USAGE') OR has_table_privilege(c.oid,'INSERT,UPDATE,DELETE,TRUNCATE')
          OR has_any_column_privilege(c.oid,'INSERT,UPDATE'))
 )
 FROM pg_roles WHERE rolname=current_user
