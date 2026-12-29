-- Shared, metadata-only assertions for this dedicated installation.
DO $guard$
DECLARE
  ddl_owner oid;
  kept boolean;
  api_on boolean;
  sender_on boolean;
  staging boolean;
  problems integer;
BEGIN
  IF current_database()<>'jkc_identity_v4' OR current_setting('listen_addresses')<>''
    OR inet_client_addr() IS NOT NULL OR current_setting('server_version_num')::int/10000<>14 OR pg_is_in_recovery()
    OR EXISTS(SELECT FROM pg_database WHERE NOT datistemplate AND datname NOT IN ('postgres','jkc_identity_v4'))
    OR EXISTS(SELECT FROM pg_namespace WHERE nspname NOT LIKE 'pg\_%' AND nspname NOT IN ('public','information_schema','jkc_identity'))
    OR EXISTS(SELECT FROM pg_class WHERE relnamespace='public'::regnamespace)
    OR EXISTS(SELECT FROM pg_proc WHERE pronamespace IN ('public'::regnamespace,'jkc_identity'::regnamespace))
    OR has_database_privilege('public',current_database(),'CREATE,CONNECT,TEMP')
    OR has_schema_privilege('public','public','CREATE,USAGE')
    OR has_schema_privilege('public','jkc_identity','CREATE,USAGE')
  THEN RAISE EXCEPTION 'identity isolation mismatch'; END IF;
  SELECT oid INTO ddl_owner FROM pg_roles WHERE rolname='jkc_v4_owner' AND NOT rolcanlogin
    AND NOT rolsuper AND NOT rolinherit AND NOT rolreplication AND NOT rolbypassrls
    AND NOT rolcreaterole AND NOT rolcreatedb AND shobj_description(oid,'pg_authid')='jkc:identity:ddl:4';
  IF ddl_owner IS NULL OR (SELECT nspowner FROM pg_namespace WHERE nspname='jkc_identity')<>ddl_owner
     OR has_database_privilege(ddl_owner,current_database(),'CREATE,CONNECT,TEMP')
     OR EXISTS(SELECT FROM pg_class WHERE relnamespace='jkc_identity'::regnamespace AND
          (relowner<>ddl_owner OR relkind NOT IN ('r','i') OR relrowsecurity OR relispartition))
     OR EXISTS(SELECT FROM pg_trigger t JOIN pg_class c ON c.oid=t.tgrelid
          WHERE c.relnamespace='jkc_identity'::regnamespace AND NOT t.tgisinternal)
     OR EXISTS(SELECT FROM pg_auth_members m JOIN pg_roles r ON (r.oid=m.roleid OR r.oid=m.member)
          WHERE r.rolname IN ('jkc_v4_owner','jkc_v4_http','jkc_v4_stage','jkc_v4_mail'))
  THEN RAISE EXCEPTION 'identity ownership mismatch'; END IF;
  kept=has_schema_privilege('jkc_v4_stage','jkc_identity','USAGE');
  SELECT rolcanlogin INTO api_on FROM pg_roles WHERE rolname='jkc_v4_http';
  SELECT rolcanlogin INTO sender_on FROM pg_roles WHERE rolname='jkc_v4_mail';
  SELECT rolcanlogin INTO staging FROM pg_roles WHERE rolname='jkc_v4_stage';
  IF (staging AND NOT kept) OR (api_on AND kept) OR (sender_on AND NOT api_on)
    OR (api_on AND NOT EXISTS (SELECT FROM jkc_identity.import_state WHERE singleton AND sealed))
    OR (sender_on AND NOT EXISTS (SELECT FROM jkc_identity.mail_allowance WHERE singleton AND exclusive
              AND total_attempts>0 AND daily_attempts>0 AND valid_until>clock_timestamp()))
  THEN RAISE EXCEPTION 'identity activation mismatch'; END IF;
  WITH required(name,tag,cap) AS (VALUES
      ('jkc_v4_http','jkc:identity:api:4',2),('jkc_v4_mail','jkc:identity:mail:4',1),
      ('jkc_v4_stage','jkc:identity:importer:4',1)
  )
  SELECT count(*) INTO problems FROM required e LEFT JOIN pg_roles r ON r.rolname=e.name WHERE
    r.oid IS NULL OR r.rolsuper OR r.rolinherit OR r.rolreplication OR r.rolbypassrls OR r.rolcreaterole
    OR r.rolcreatedb OR r.rolconnlimit<>e.cap OR shobj_description(r.oid,'pg_authid') IS DISTINCT FROM e.tag
    OR has_database_privilege(r.oid,current_database(),'CREATE,TEMP')
    OR has_database_privilege(r.oid,current_database(),'CONNECT') IS DISTINCT FROM (kept OR e.name<>'jkc_v4_stage')
    OR has_schema_privilege(r.oid,'jkc_identity','USAGE') IS DISTINCT FROM (kept OR e.name<>'jkc_v4_stage')
    OR has_schema_privilege(r.oid,'jkc_identity','CREATE') OR has_schema_privilege(r.oid,'public','CREATE,USAGE')
    OR NOT coalesce(r.rolconfig @> ARRAY['statement_timeout=3s','lock_timeout=250ms',
          'idle_in_transaction_session_timeout=4s','max_parallel_workers_per_gather=0','work_mem=2MB',
          'default_transaction_read_only='||CASE WHEN r.rolcanlogin THEN 'off' ELSE 'on' END],false)
    OR EXISTS(SELECT FROM pg_db_role_setting s WHERE s.setrole=r.oid AND
          s.setdatabase=(SELECT oid FROM pg_database WHERE datname=current_database()));
  IF problems<>0 THEN RAISE EXCEPTION 'identity role mismatch'; END IF;

  -- Each permission is compared as an effective column or table privilege.
  -- Empty selection means no rights. '*' also requires the whole-table grant.
  WITH expected(who,rel,rd,ins,upd,del) AS (VALUES
    ('http','accounts','*','id email nickname password_hash state','password_hash nickname state avatar_id last_login',false),
    ('http','sessions','*','*','guard',true),
    ('http','watchlist','*','*','',true),
    ('http','settings','*','*','*',true),
    ('http','avatars','*','*','*',true),
    ('http','throttle','*','*','*',true),
    ('http','account_closures','*','*','',false),
    ('http','audit','','*','',false),
    ('http','enrollment','*','*','requested_at digest expires_at attempts next_attempt delivery',true),
    ('http','recovery','*','*','requested_at digest expires_at attempts next_attempt delivery',true),
    ('http','mail_health','*','','',false),
    ('http','import_state','sealed','','',false),
    ('mail','mail_allowance','singleton daily_attempts total_attempts exclusive valid_until','','singleton',false),
    ('mail','mail_budget','*','day','attempts',false),
    ('mail','mail_health','*','*','observed_at',true),
    ('mail','import_state','sealed','','',false),
    ('mail','accounts','id email state','','',false),
    ('mail','enrollment','*','','delivery digest expires_at attempts next_attempt',false),
    ('mail','recovery','*','','delivery digest expires_at attempts next_attempt',false),
    ('stage','accounts','*','id email nickname password_hash state last_login created_at',
         'email nickname password_hash state last_login created_at avatar_id',false),
    ('stage','legacy','*','*','*',false),
    ('stage','settings','*','*','',true),
    ('stage','watchlist','*','*','',true),
    ('stage','avatars','*','*','',true),
    ('stage','import_state','*','*','*',false),
    ('stage','sessions','account_id','','',false),
    ('stage','account_closures','account_id','','',false),
    ('stage','recovery','account_id','','',false),
    ('stage','enrollment','requested_at','','',false),
    ('stage','audit','recorded_at','','',false),
    ('stage','mail_health','singleton','','',false),
    ('stage','throttle','hits','','',false)
  ), relations AS (
    SELECT oid,relname FROM pg_class WHERE relnamespace='jkc_identity'::regnamespace AND relkind='r'
  ), grid AS (
    SELECT r.oid, g.id, coalesce(e.rd,'') rd, coalesce(e.ins,'') ins, coalesce(e.upd,'') upd,coalesce(e.del,false) del
      FROM relations r CROSS JOIN (VALUES('http','jkc_v4_http'::regrole::oid),('mail','jkc_v4_mail'::regrole::oid),
         ('stage','jkc_v4_stage'::regrole::oid)) g(k,id)
      LEFT JOIN expected e ON e.who=g.k AND r.relname=e.rel AND (kept OR g.k<>'stage')
  ), invalid AS (
    SELECT 1 FROM relations r WHERE NOT EXISTS(SELECT FROM expected e WHERE e.rel=r.relname)
      OR has_any_column_privilege('public',r.oid,'SELECT,INSERT,UPDATE,REFERENCES')
      OR has_table_privilege('public',r.oid,'DELETE,TRUNCATE,TRIGGER')
    UNION ALL
    SELECT 1 FROM expected e WHERE NOT EXISTS(SELECT FROM relations r WHERE r.relname=e.rel)
    UNION ALL
    SELECT 1 FROM grid g
     WHERE has_table_privilege(g.id,g.oid,'DELETE')<>g.del OR has_table_privilege(g.id,g.oid,'TRUNCATE,TRIGGER')
       OR has_any_column_privilege(g.id,g.oid,'REFERENCES')
       OR has_table_privilege(g.id,g.oid,'SELECT')<>(g.rd='*')
       OR has_table_privilege(g.id,g.oid,'INSERT')<>(g.ins='*')
       OR has_table_privilege(g.id,g.oid,'UPDATE')<>(g.upd='*')
       OR EXISTS(SELECT FROM pg_attribute a WHERE a.attrelid=g.oid AND a.attnum>0 AND NOT a.attisdropped AND (
          has_column_privilege(g.id,g.oid,a.attnum,'SELECT')<>(g.rd='*' OR a.attname=ANY(string_to_array(g.rd,' ')))
       OR has_column_privilege(g.id,g.oid,a.attnum,'INSERT')<>(g.ins='*' OR a.attname=ANY(string_to_array(g.ins,' ')))
       OR has_column_privilege(g.id,g.oid,a.attnum,'UPDATE')<>(g.upd='*' OR a.attname=ANY(string_to_array(g.upd,' ')))))
    UNION ALL
    SELECT 1 FROM grid g CROSS JOIN LATERAL unnest(
          string_to_array(replace(g.rd||' '||g.ins||' '||g.upd,'*',''),' ')) n
        WHERE n<>'' AND NOT EXISTS(SELECT FROM pg_attribute a WHERE a.attrelid=g.oid
             AND a.attnum>0 AND NOT a.attisdropped AND a.attname=n)
    UNION ALL
    SELECT 1 FROM relations r JOIN pg_class c ON c.oid=r.oid CROSS JOIN LATERAL aclexplode(c.relacl) a
        WHERE a.grantee<>c.relowner AND (a.is_grantable OR a.grantee NOT IN (SELECT id FROM grid))
    UNION ALL
    SELECT 1 FROM relations r JOIN pg_attribute x ON x.attrelid=r.oid CROSS JOIN LATERAL aclexplode(x.attacl) a
        WHERE a.grantee<>ddl_owner AND (a.is_grantable OR a.grantee NOT IN (SELECT id FROM grid))
  ) SELECT count(*) INTO problems FROM invalid;
  IF problems<>0 THEN RAISE EXCEPTION 'identity table access mismatch'; END IF;
END $guard$;
