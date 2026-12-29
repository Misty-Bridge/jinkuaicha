"""PG14 tests. Generated records in memory. No secrets, remote API, SMTP or real roles."""
from pathlib import Path
import os, subprocess as sp, sys, uuid, json

assert os.environ['PGDATABASE']=='jkc_identity_v4'
assert os.environ['PGUSER']=='jkc_synthetic' and os.environ['PGPORT']=='25431'
assert Path(os.environ['PGHOST']).resolve().as_posix().startswith('/tmp/jkc01-pg.')
count=0

def check(expr):
    global count
    if not expr:raise AssertionError('isolated test step '+str(count+1))
    count+=1

def sql(q='',args=(),deny=False,actor='jkc_synthetic'):
    cmd=['psql','-XqAtw','-v','ON_ERROR_STOP=1','-U',actor,*args]
    p=sp.run(cmd,input=q.encode(),capture_output=True,timeout=8)
    if not deny and p.returncode:
        print('positive test refused step',count+1,file=sys.stderr)
    check((p.returncode!=0)==deny)
    return p.stdout.decode().strip()

def phase(name,deny=False):
    outcome=sql(args=['-v','phase='+name,'-f','phase.sql'],deny=deny)
    if not deny:return json.loads(outcome.splitlines()[-1])

def state(deny=False):
    outcome=sql(args=['-f','check.sql'],deny=deny)
    if not deny:return json.loads(outcome.splitlines()[-1])

def deny_acl(grant,revoke):
    sql(grant)
    state(True)
    phase('open-import',True)
    sql(revoke)
    check(not state()['import_enabled'])

def fake(n):
    return dict(profile=dict(id=str(uuid.uuid4()),email=f'seed{n}@example.invalid',
       nickname='sample',role='user',status='active',avatar_ref=None,
       created_at='2024-09-21T02:03:04+00:00',last_login=None,
       fund_favorites=[],user_watchlist=[],settings=None),confirmed=False,credential=None)
rows=[fake(1),fake(2)]
rows[0]['profile']['fund_favorites'].append(dict(fund_code='560001',added_at='2024-11-07T02:03:04.104+00:00'))
payload=dict(users=2,profiles=2,verified=0,favorites=1,owners=1,settings=0,mfa=0,rows=rows)
def transfer(mode,generation=0,deny=False):
    v={k:os.environ[k] for k in ('PGHOST','PGPORT','PATH','PGDATABASE')}
    v['PGUSER']='jkc_v4_stage'
    v['LD_LIBRARY_PATH']=os.environ.get('LD_LIBRARY_PATH','')
    cmd=[v['PGHOST']+'/import-test','--'+mode]
    if mode!='check':cmd.extend(['--expect','2,0,1,1,0,0,0,0','--generation',str(generation)])
    if os.getuid()==0:cmd=['runuser','-u','nobody','--','env','LD_LIBRARY_PATH='+v['LD_LIBRARY_PATH']]+cmd
    p=sp.run(cmd,env=v,input=json.dumps(payload).encode(),capture_output=True,timeout=8)
    check(b'example.invalid' not in p.stdout+p.stderr and len(p.stderr+p.stdout)<700)
    check((p.returncode!=0)==deny)
    if not deny:return json.loads(p.stdout)

check(state()==dict(import_enabled=False,import_withdrawn=False,api_enabled=False,mail_enabled=False,
                    import_sealed=False,schema_tables=15,application_connections=0))
sql(args=['-f','bootstrap.sql'],deny=True)
for action in ['retire-import','open-api','open-mail','invalid']:
    phase(action,True)
for who in ['jkc_v4_stage','jkc_v4_owner','jkc_v4_http','jkc_v4_mail']:
    sql('SELECT 1',deny=True,actor=who)
for plus,minus in [
    ('GRANT UPDATE(role) ON jkc_identity.accounts TO jkc_v4_http',
     'REVOKE UPDATE(role) ON jkc_identity.accounts FROM jkc_v4_http'),
    ('GRANT SELECT(password_hash) ON jkc_identity.accounts TO jkc_v4_mail',
     'REVOKE SELECT(password_hash) ON jkc_identity.accounts FROM jkc_v4_mail'),
    ('GRANT SELECT(email) ON jkc_identity.accounts TO PUBLIC',
     'REVOKE SELECT(email) ON jkc_identity.accounts FROM PUBLIC'),
    ('GRANT jkc_v4_owner TO jkc_v4_http','REVOKE jkc_v4_owner FROM jkc_v4_http'),
    ('ALTER ROLE jkc_v4_mail IN DATABASE jkc_identity_v4 SET lock_timeout TO 0',
     'ALTER ROLE jkc_v4_mail IN DATABASE jkc_identity_v4 RESET lock_timeout'),
    ('GRANT TEMP ON DATABASE jkc_identity_v4 TO jkc_v4_stage',
     'REVOKE TEMP ON DATABASE jkc_identity_v4 FROM jkc_v4_stage'),
    ('GRANT SELECT ON jkc_identity.accounts TO jkc_v4_stage WITH GRANT OPTION',
     'REVOKE GRANT OPTION FOR SELECT ON jkc_identity.accounts FROM jkc_v4_stage'),
    ('ALTER ROLE jkc_v4_http CONNECTION LIMIT 4','ALTER ROLE jkc_v4_http CONNECTION LIMIT 2'),
    ('ALTER ROLE jkc_v4_mail BYPASSRLS','ALTER ROLE jkc_v4_mail NOBYPASSRLS')
]:
    deny_acl(plus,minus)

phase('hold')
check(phase('open-import')['import_enabled'])
phase('open-import',True)
phase('open-api',True)
phase('open-mail',True)
sql('SELECT nickname FROM jkc_identity.accounts LIMIT 0',actor='jkc_v4_stage')
sql('UPDATE jkc_identity.accounts SET role=role WHERE false',deny=True,actor='jkc_v4_stage')
check(transfer('check')['added']==2)
check(transfer('apply')['generation']==1)
check(not state()['import_sealed'])
phase('hold')
check(not state()['import_enabled'])
phase('retire-import',True)
phase('open-api',True)
phase('open-import')
check(transfer('check')['added']==0)
check(transfer('seal',1)['sealed'])
phase('retire-import',True)
phase('hold')
phase('open-import',True)
phase('open-api',True)
closed=phase('retire-import')
check(closed['import_sealed'] and closed['import_withdrawn'] and not closed['import_enabled'])
phase('open-import',True)
phase('retire-import',True)
transfer('check',deny=True)
check(phase('open-api')['api_enabled'])
phase('open-mail',True)
check(sql("SELECT count(*) FROM jkc_identity.watchlist",actor='jkc_v4_http')=='1')
sql('SELECT 1 FROM jkc_identity.legacy',deny=True,actor='jkc_v4_http')
sql('UPDATE jkc_identity.accounts SET role=role WHERE false',deny=True,actor='jkc_v4_http')
sql('SELECT 1 FROM jkc_identity.mail_allowance',deny=True,actor='jkc_v4_http')
sql("INSERT INTO jkc_identity.mail_allowance(singleton,daily_attempts,total_attempts,exclusive,valid_until) VALUES(true,2,4,false,now()+interval '1 hour')")
phase('open-mail',True)
sql("UPDATE jkc_identity.mail_allowance SET exclusive=true,valid_until=now()-interval '5 seconds'")
phase('open-mail',True)
sql("UPDATE jkc_identity.mail_allowance SET valid_until=now()+interval '1 hour'")
sql("INSERT INTO jkc_identity.mail_budget(day,attempts) VALUES((now() AT TIME ZONE 'Asia/Shanghai')::date,2)")
phase('open-mail',True)
sql("UPDATE jkc_identity.mail_budget SET day=day-1,attempts=4")
phase('open-mail',True)
sql("UPDATE jkc_identity.mail_budget SET attempts=3")
check(phase('open-mail')['mail_enabled'])
sql('SELECT password_hash FROM jkc_identity.accounts LIMIT 0',deny=True,actor='jkc_v4_mail')
sql('UPDATE jkc_identity.mail_allowance SET daily_attempts=4 WHERE false',deny=True,actor='jkc_v4_mail')
sql("UPDATE jkc_identity.mail_allowance SET valid_until=now()-interval '5 seconds'")
state(True)
check(not phase('hold-mail')['mail_enabled'])
check(phase('hold')['import_withdrawn'])
check(phase('open-api')['api_enabled'])
check(not phase('hold')['api_enabled'])
print('identity deployment checks',count,'synthetic only')
