"""Exercise staging with a generated source shape on the test-only PG14 socket."""
import struct,zlib,copy,os,json,uuid,subprocess,sys,secrets,string,threading,concurrent.futures

checks=0
def check(v):
    global checks
    if not v:raise AssertionError("test invariant")
    checks+=1
check(os.environ['PGHOST'].startswith('/tmp/jkc01-pg.') and os.environ['PGUSER']=='jkc_synthetic')
check(os.environ['PGPORT']=='25431' and os.environ['PGDATABASE']=='postgres')
def sql(q):
    p=subprocess.run(['psql','-XAtqw','-v','ON_ERROR_STOP=1'],input=q.encode(),capture_output=True,timeout=5)
    check(not p.returncode)
    return p.stdout.decode().strip()
def pixel():
    def block(name,raw):
        return struct.pack('!I',len(raw))+name+raw+struct.pack('!I',zlib.crc32(name+raw))
    return (bytes.fromhex('89504e470d0a1a0a')+block(b'IHDR',struct.pack('!IIBBBBB',1,1,8,6,0,0,0))+
            block(b'IDAT',zlib.compress(bytes([0,1,2,3,255])))+block(b'IEND',b'')).hex()
def challenge():
    # Shape-only synthetic bcrypt fixture. Password verification and hashing
    # upgrades are exercised by the separate real HTTP endpoint suite.
    return '$2b$05$'+''.join(secrets.choice(string.ascii_letters+string.digits) for i in range(53))
def account(n,verified=True,admin=False):
    return dict(profile=dict(id=str(uuid.uuid4()),email=f'synthetic{n}@example.invalid',
          nickname='test',role='admin' if admin else 'user',status='active',avatar_ref=None,
          created_at='2024-09-21T02:03:04+00:00',last_login=None,fund_favorites=[],
          user_watchlist=[],settings=None),confirmed=verified,credential=challenge() if verified else None)
def favorite(code):
    return dict(fund_code=f'{code:06}',added_at='2024-11-07T02:03:04.104+00:00')
def report(records):
    pr=[r['profile'] for r in records]
    return dict(users=len(pr),profiles=len(pr),verified=sum(r['confirmed'] for r in records),
      favorites=sum(len(u['fund_favorites']) for u in pr),owners=sum(bool(u['fund_favorites']) for u in pr),
      settings=sum(u['settings'] is not None for u in pr),mfa=0,rows=records)
def call(mode,v,expected=None,gen=0,deny=False,err=False):
    target=os.environ['PGHOST']+'/import-test'
    cmd=[target,'--'+mode]
    if mode!='check':cmd.extend(['--expect',expected,'--generation',str(gen)])
    clean={k:os.environ[k] for k in ('PATH','PGHOST','PGDATABASE','PGPORT','LD_LIBRARY_PATH')}
    clean['PGUSER']='jkc_import_test'
    if os.getuid()==0:
        cmd=['runuser','-u','nobody','--','env','LD_LIBRARY_PATH='+clean['LD_LIBRARY_PATH']]+cmd
    payload=v if isinstance(v,str) else json.dumps(v)
    proc=subprocess.run(cmd,env=clean,input=payload.encode(),capture_output=True,timeout=15)
    raw=(proc.stdout+proc.stderr).decode()
    check(len(raw)<800 and 'example.invalid' not in raw and '$2b$' not in raw and 'nickname' not in raw)
    if err:return proc.returncode
    if proc.returncode and not deny:print(proc.stderr.decode()[:80],file=sys.stderr)
    check(proc.returncode==(2 if deny else 0))
    return json.loads(proc.stdout) if not deny else {}
def snap():
    return sql('''SELECT (SELECT count(*) FROM jkc_identity.accounts),
      (SELECT count(*) FROM jkc_identity.accounts WHERE state='active'),
      (SELECT count(*) FROM jkc_identity.accounts WHERE state='pending'),
      (SELECT count(*) FROM jkc_identity.accounts WHERE role<>'user'),
      (SELECT count(*) FROM jkc_identity.watchlist),(SELECT count(*) FROM jkc_identity.settings),
      (SELECT count(*) FROM jkc_identity.sessions),(SELECT count(*) FROM jkc_identity.legacy),
      (SELECT generation FROM jkc_identity.import_state),(SELECT sealed FROM jkc_identity.import_state)''')

start=[account(1),account(2,False),account(3,True,True)]
start[0]['profile']['fund_favorites']=[favorite(1),favorite(2)]
start[2]['profile']['status']='banned'
start[2]['profile']['settings']=dict(default_page='lof',dark_mode='auto',page_size=20,show_suspended=True,columns_config={'cols':['nav']})
v=report(start)
first='3,2,2,1,1,1,1,0'
s=call('check',v)
check(s['added']==3 and s['generation']==0 and not s['sealed'])
check(snap()=='0|0|0|0|0|0|0|0||')
for f in ['mfa','users','favorites','verified','owners','profiles','settings']:
    call('check',{**v,f:v[f]+1},deny=True)
for edit in ['duplicate_id','duplicate_email','avatar','partial_confirm','invalid_hash','unverified_hash',
             'other_list','unsafe_code','extra_key','unknown_role','invalid_prefs','empty_uuid']:
    rows=copy.deepcopy(start)
    x,y=rows[:2]
    if edit=='duplicate_id':y['profile']['id']=x['profile']['id']
    if edit=='duplicate_email':y['profile']['email']=x['profile']['email'].upper()
    if edit=='avatar':y['profile']['avatar_ref']='https://example.invalid/obj.png'
    if edit=='partial_confirm':x['credential']=None
    if edit=='invalid_hash':x['credential']='invalid'
    if edit=='unverified_hash':y['credential']=challenge()
    if edit=='other_list':x['profile']['user_watchlist']=[favorite(3)]
    if edit=='unsafe_code':x['profile']['fund_favorites'][0]['fund_code']='1'
    if edit=='extra_key':x['profile']['debug']=True
    if edit=='unknown_role':y['profile']['role']='power'
    if edit=='invalid_prefs':rows[2]['profile']['settings']['columns_config']={'__proto__':{}}
    if edit=='empty_uuid':x['profile']['id']=str(uuid.UUID(int=0))
    call('check',report(rows),deny=True)
call('check','{"profiles":3,"profiles":3}',deny=True)
call('apply',v,first,1,True)
call('apply',v,'2,2,2,1,1,1,1,0',0,True)
call('seal',v,first,0,True)
check(snap()=='0|0|0|0|0|0|0|0||')
r=call('apply',v,first)
check(r['added']==3 and r['generation']==1 and not r['sealed'])
check(snap()=='3|1|1|0|2|1|0|3|1|f')
check(sql("SELECT count(*) FROM jkc_identity.legacy WHERE snapshot ? 'credential' OR snapshot ? 'password'")=='0')
check(sql("SELECT count(*) FROM jkc_identity.accounts WHERE state='pending' AND password_hash IS NOT NULL")=='0')
r=call('apply',report(start[::-1]),first,1)
check(r['generation']==1 and r['added']==r['changed']==0)
call('check',report(start[:-1]),deny=True)
invalid=copy.deepcopy(start)
invalid[0].update(confirmed=False,credential=None)
call('check',report(invalid),deny=True)
# Early updates cannot leak through a later malformed timestamp.
incomplete=copy.deepcopy(start)
incomplete[0]['profile']['nickname']='first-change'
incomplete[1]['profile']['created_at']='2024-11-31T12:00:00Z'
call('check',report(incomplete),deny=True)
call('apply',report(incomplete),first,1,True)
for invalid_time in ('2024-02-30T10:00:00Z','2024-11-30T25:00:00Z','2024-11-30T10:00:00+15:31',
                     '2024-11-30T10:60:00Z','2024-11-30T10:00:59.1234567Z','2024-11-30T10:00:59..1Z'):
    incomplete[1]['profile']['created_at']=invalid_time
    call('check',report(incomplete),deny=True)
check(snap()=='3|1|1|0|2|1|0|3|1|f')
check(call('check',v)['changed']==0)
latest=copy.deepcopy(start)
latest[0]['profile'].update(nickname='revised',fund_favorites=[favorite(3)])
latest[0]['credential']=challenge()
latest[1].update(confirmed=True,credential=challenge())
latest[2]['profile']['settings']=None
latest.append(account(4,False))
new=report(latest)
second='4,3,1,1,0,1,1,0'
call('seal',new,second,1,True)
call('apply',new,second,0,True)
check(call('check',new)['changed']==3)
with concurrent.futures.ThreadPoolExecutor(2) as pool:
    outcomes=list(pool.map(lambda _:call('apply',new,second,1,err=True),range(2)))
check(sorted(outcomes)==[0,2])
check(snap()=='4|2|1|0|1|0|0|4|2|f')
check(call('apply',new,second,2)['changed']==0)
check(sql("SELECT count(*) FROM jkc_identity.accounts a JOIN jkc_identity.legacy l ON a.id=l.account_id WHERE a.role='user' AND l.source_role='admin'")=='1')
# Detect a changed audit field even if the snapshot and account are intact.
for column, original, wrong in [('source_role','admin','user'),('source_status','banned','active')]:
    before=snap()
    where=f"snapshot->>'{column[7:]}'='{original}'"
    check(sql(f"UPDATE jkc_identity.legacy SET {column}='{wrong}' WHERE {where} RETURNING 1")=='1')
    call('check',new,deny=True)
    call('apply',new,second,2,True)
    call('seal',new,second,2,True)
    check(snap()==before)
    check(sql(f"SELECT {column} FROM jkc_identity.legacy WHERE {where}")==wrong)
    sql(f"UPDATE jkc_identity.legacy SET {column}='{original}' WHERE {where}")
check(call('seal',new,second,2)['sealed'])
call('apply',new,second,2,True)
check(snap()=='4|2|1|0|1|0|0|4|2|t')
# A separate, synthetic full import of the aggregate sizes in the rehearsal.
# Neither the production account IDs nor personal details are used.
sql('CREATE DATABASE import_shape')
os.environ['PGDATABASE']='import_shape'
for src in ('../schema.sql','../grants.sql'):
    p=subprocess.run(['psql','-XAtqw','-v','ON_ERROR_STOP=1','-v','api_role=jkc_http_test',
       '-v','mail_role=jkc_mail_test','-v','import_role=jkc_import_test','-f',src],capture_output=True,timeout=10)
    check(p.returncode==0)
group=[account(i,i<23) for i in range(29)]
for i in range(97):
    group[i%8]['profile']['fund_favorites'].append(favorite(i+1000))
a=report(group)
counts='29,23,97,8,0,0,0,0'
check(call('check',a)['added']==29)
check(call('apply',a,counts)['generation']==1)
check(snap()=='29|23|6|0|97|0|0|29|1|f')
delta=copy.deepcopy(group)
delta[3]['profile']['fund_favorites'][0]=favorite(2000)
delta[4]['credential']=challenge()
delta[5]['profile']['nickname']='difference'
next_source=report(delta)
check(call('check',next_source)['changed']==3)
call('seal',next_source,counts,1,True)
check(call('apply',next_source,counts,1)['generation']==2)
check(snap()=='29|23|6|0|97|0|0|29|2|f')
if os.environ.get('JKC_TEST_PNG')=='1':
    changed=copy.deepcopy(delta)
    changed[4]['profile']['avatar_ref']='avatar.png'
    changed[4]['avatar_png_hex']=pixel()
    data=report(changed)
    bad=copy.deepcopy(data)
    bad['rows'][4]['avatar_png_hex']+='00'
    call('check',bad,deny=True)
    check(call('check',data)['avatars']==1)
    call('apply',data,counts,2,True)
    check(call('apply',data,counts[:-1]+'1',2)['generation']==3)
    check(sql("select count(*) from jkc_identity.avatars v join jkc_identity.accounts a on a.id=v.account_id and a.avatar_id=v.object_id")=='1')
    check(call('apply',next_source,counts,3)['generation']==4)
    check(sql('select count(*) from jkc_identity.avatars')=='0')
    generation=4
else:
    generation=2
check(call('seal',next_source,counts,generation)['sealed'])
check(snap()=='29|23|6|0|97|0|0|29|'+str(generation)+'|t')
call('apply',next_source,counts,generation,True)
print('PASS isolated import checks='+str(checks)+' png='+str(generation==4))
