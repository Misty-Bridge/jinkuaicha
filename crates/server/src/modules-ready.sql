SELECT current_user='jkc_modules' AND current_database()='jkc_identity'
 AND current_user=session_user AND NOT (rolsuper OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls OR rolinherit)
 AND NOT EXISTS(SELECT FROM pg_auth_members WHERE member=pg_roles.oid)
 AND NOT has_database_privilege(current_database(),'CREATE')
 AND NOT EXISTS(SELECT FROM unnest(ARRAY['public','jkc_identity','jkc_ops','jkc_formula']) n
   WHERE has_schema_privilege(n,'CREATE') OR NOT has_schema_privilege(n,'USAGE'))
 AND NOT EXISTS(SELECT FROM pg_class t JOIN pg_namespace n ON n.oid=t.relnamespace
    WHERE (n.nspname IN ('public','jkc_identity') OR (n.nspname='jkc_ops' AND t.relname='fund_projection')) AND t.relkind IN ('r','p','v','m','f') AND (
      has_table_privilege(t.oid,'DELETE,TRUNCATE,TRIGGER') OR has_any_column_privilege(t.oid,'INSERT,UPDATE,REFERENCES')
      OR EXISTS(SELECT FROM pg_attribute c WHERE c.attrelid=t.oid AND c.attnum>0 AND NOT c.attisdropped
      AND has_column_privilege(t.oid,c.attnum,'SELECT') IS DISTINCT FROM (
        (n.nspname='jkc_identity' AND ((t.relname='accounts' AND c.attname IN ('id','state','role','nickname'))
          OR (t.relname='sessions' AND c.attname IN ('digest','account_id','expires_at'))
          OR (t.relname='account_closures' AND c.attname='account_id')))
        OR (n.nspname='jkc_ops' AND t.relname='fund_projection' AND c.attname IN
        ('code','trade_date','close','nav','premium_rate','turnover_rate','change_pct','amount','volume','nav_date','nav_type'))))))
 AND has_column_privilege('jkc_identity.accounts','role','SELECT')
 AND has_column_privilege('jkc_identity.sessions','digest','SELECT')
 AND has_column_privilege('jkc_identity.account_closures','account_id','SELECT')
 AND has_column_privilege('jkc_ops.fund_projection','code','SELECT')
 AND has_column_privilege('jkc_ops.fund_projection','nav_date','SELECT')
 AND has_column_privilege('jkc_ops.fund_projection','nav_type','SELECT')
 AND NOT EXISTS(SELECT FROM unnest(ARRAY['id','action','status','created_at']) c WHERE NOT has_column_privilege('jkc_ops.audit',c,'SELECT'))
 AND NOT has_column_privilege('jkc_ops.audit','actor','SELECT')
 AND NOT has_any_column_privilege('jkc_ops.audit','INSERT')
 AND NOT has_table_privilege('jkc_ops.audit','DELETE,TRUNCATE')
 AND NOT has_any_column_privilege('jkc_ops.audit','UPDATE')
 AND NOT EXISTS(SELECT FROM unnest(ARRAY['jkc_formula.groups','jkc_formula.formulas','jkc_ops.alerts']) tab
    CROSS JOIN unnest(ARRAY['SELECT','INSERT','UPDATE','DELETE']) priv
    WHERE NOT has_table_privilege(tab,priv))
 FROM pg_roles WHERE rolname=current_user
