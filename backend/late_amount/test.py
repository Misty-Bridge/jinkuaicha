"""Only synthetic instruments, prices, times, provider bodies and receipts."""
from pathlib import Path
import copy,datetime,hashlib,json,os,sys,time
P=Path(__file__).resolve().parent
assert __debug__ and sys.flags.isolated and sys.dont_write_bytecode
assert [l.split(':')[0].strip() for l in Path('/proc/net/dev').read_text().splitlines() if ':' in l]==['lo']
root=Path(os.environ['JKC_BACKEND'])
sys.path.insert(0,str(root/'tests'))
from isolation import Sandbox
class PG(Sandbox):
 def start_redis(self):pass
DAY='2024-06-14'
CODE='199991'
CTRL='199992'
def dump(x):return json.dumps(x,sort_keys=True,separators=(',',':'))
def sha(s):return hashlib.sha256(s.encode()).hexdigest()
def run(box):
 q=box.sql
 for f in [root/'storage/schema.sql',root/'storage/archive.sql',P/'schema.sql']:q(f.read_text())
 q("""REVOKE CREATE ON SCHEMA public FROM PUBLIC;
 CREATE ROLE qa_late LOGIN NOINHERIT;
 CREATE ROLE qa_writer LOGIN NOINHERIT;
 CREATE ROLE qa_lock LOGIN NOINHERIT;
 GRANT SELECT ON trade_calendar,fund_info,fund_category,archive_daily,fund_daily,jkc_archive_revision,jkc_late_amount TO qa_writer;
 GRANT SELECT ON trade_calendar,fund_info,fund_category,archive_daily,fund_daily,jkc_archive_revision,jkc_late_amount,jkc_late_freeze TO qa_late,qa_lock;
 GRANT INSERT(fingerprint,day,code,legacy_sha,daily_sha,raw_cny,first_received,proof) ON jkc_late_amount TO qa_writer;
 GRANT INSERT(run_key,day,code,deadline_ms,result) ON jkc_late_freeze TO qa_lock;
 INSERT INTO trade_calendar VALUES('2024-06-14',true);
 INSERT INTO fund_info(code,name,market) VALUES('199991','Synthetic','SZ');
 INSERT INTO fund_category VALUES('199991','ETF');
 INSERT INTO fund_daily(code,trade_date,open,high,low,close,volume,nav_date,nav,nav_type,data_source,created_at,updated_at)
 VALUES('199991','2024-06-14',1,1.04,0.98,1.02,10,'2024-06-14',1,'confirmed','tencent_kline','2024-06-15','2024-06-15');
 INSERT INTO archive_daily(trade_date,due_at,state,run_id,attempts,expected,saved,receipt,updated_at)
 VALUES('2024-06-14','2024-06-15 08:30','manual','fixture',3,2,1,'{"codes":["199993"],"missing_codes":["199991"]}','2024-06-15 09:35');""")
 def source():return q("SELECT to_jsonb(a)::text,to_jsonb(f)::text FROM archive_daily a,fund_daily f")
 original=source()
 def cli(op,fail=False,**params):
  j=dict(day=DAY,code=CODE,op=op,**params)
  p=box.run([Path(os.environ['JKC_LATE_DRIVER'])],text=dump(j),check=False,timeout=5)
  if fail:
   assert p.returncode in [2,3],op
   return
  assert p.returncode==0,(op,p.returncode,p.stderr[:64])
  return json.loads(p.stdout)
 base=cli('inspect')
 assert base=={'daily_sha':'31761fbf1dbcadb87f32edce0100af881b1881edf235e214fc4f9e45b6796195',
               'legacy_sha':'1989c7490b366ec0c3b3c311d6fc3fe39b757a5fde63b80e11482d970c6f5144'}
 print('PASS fixed synthetic daily/legacy fingerprints')
 def official(c,amount):
  return dict(code='0',datetime='2024-06-14 15:30',data=dict(code=c,name='S'+c,marketTime='2024-06-14 15:30:00',now='1.020',open='1.000',high='1.040',low='0.980',volume=10,amount=amount))
 def em(c,amount):
  return dict(f12=c,f13=0,f14='S'+c,f2=1020,f5=10,f6=amount,f124=1718350200,f297=20240614)
 def raw(amt=1017.125):
  return [official(CODE,amt),official(CTRL,1000),dict(rc=0,data=dict(diff=[em(CODE,amt),em(CTRL,1000)])),
    dict(code=0,data={'sz'+CODE:dict(qt={'sz'+CODE:['51','Synthetic',CODE]},day=[[DAY,'1.000','1.020','1.040','0.980','10.0']])})]
 def candidate(data=None):
  m=dict(**base,control=CTRL,versions=[sha('collector'+str(i)) for i in range(4)],
   raw=[dump(x) for x in (data or raw())],ms=[1718500200000+100*i for i in range(4)])
  m['pin']=cli('hash',**m);return m
 a=candidate()
 # Three different logins. Check both first inserts and retries, including
 # currently effective indirect grants. Successful grants alone are not proof.
 from concurrent.futures import ThreadPoolExecutor
 amount_cols='INSERT(fingerprint,day,code,legacy_sha,daily_sha,raw_cny,first_received,proof) ON jkc_late_amount'
 freeze_cols='INSERT(run_key,day,code,deadline_ms,result) ON jkc_late_freeze'
 def lock(tag):return dict(key=tag,deadline=int(time.time()*1000)+180000)
 for who in ['qa_late','qa_lock']:cli('add',fail=True,test_role=who,**a)
 for who in ['qa_late','qa_writer']:cli('freeze',fail=True,test_role=who,**lock('denied'))
 assert q('SELECT count(*) FROM jkc_late_freeze')=='0'
 assert q('SELECT count(*) FROM jkc_late_amount')=='0'
 print('PASS three login identities and four wrong-purpose refusals',flush=True)
 q('CREATE ROLE indirect_clock NOLOGIN; ALTER ROLE qa_writer INHERIT; ALTER ROLE qa_lock INHERIT')
 for role,op,table,col in [('qa_writer','add','jkc_late_amount','recorded'),('qa_lock','freeze','jkc_late_freeze','locked')]:
  for channel in ['direct','inherited','PUBLIC']:
   target={'direct':role,'inherited':'indirect_clock','PUBLIC':'PUBLIC'}[channel]
   if target=='indirect_clock':q(f'GRANT indirect_clock TO {role}')
   for mode in [f'INSERT({col})','INSERT']:
    q(f'GRANT {mode} ON {table} TO {target}')
    assert q(f"SELECT has_column_privilege('{role}','{table}','{col}','INSERT')")=='t'
    cli(op,fail=True,**(a if op=='add' else lock('clock')))
    cli('current',fail=True,test_role=role)
    if channel=='PUBLIC':cli('current',fail=True)
    q(f'REVOKE {mode} ON {table} FROM {target}')
    if target==role and mode=='INSERT':q('GRANT '+(amount_cols if op=='add' else freeze_cols)+' TO '+role)
    assert q(f"SELECT has_column_privilege('{role}','{table}','{col}','INSERT')")=='f'
   if target=='indirect_clock':q(f'REVOKE indirect_clock FROM {role}')
   assert cli('current',test_role=role)['status']=='missing'
 print('PASS 12 clock grants direct / inherited / PUBLIC x column / table x two identities, effective privileges verified',flush=True)
 for role,op,grant in [('qa_writer','add',freeze_cols),('qa_lock','freeze',amount_cols),
                       ('qa_writer','add','INSERT(result) ON jkc_late_freeze'),('qa_lock','freeze','INSERT(day) ON jkc_late_amount')]:
  q('GRANT '+grant+' TO '+role)
  cli(op,fail=True,**(a if op=='add' else lock('mixed')))
  q('REVOKE '+grant+' FROM '+role)
 q('GRANT INSERT(day) ON jkc_late_amount TO PUBLIC')
 cli('add',fail=True,**a)
 q('REVOKE INSERT(day) ON jkc_late_amount FROM PUBLIC')
 q('REVOKE INSERT(proof) ON jkc_late_amount FROM qa_writer')
 cli('add',fail=True,**a)
 q('GRANT INSERT(proof) ON jkc_late_amount TO qa_writer WITH GRANT OPTION')
 cli('add',fail=True,**a)
 q('REVOKE GRANT OPTION FOR INSERT(proof) ON jkc_late_amount FROM qa_writer')
 assert q('SELECT count(*) FROM jkc_late_amount')=='0' and q('SELECT count(*) FROM jkc_late_freeze')=='0'
 print('PASS mixed roles/extra columns, PUBLIC data column, missing grant and grant option refused',flush=True)
 q("""CREATE FUNCTION pause_insert() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN
 PERFORM pg_sleep(1.6); RETURN NEW; END $$""")
 for who,op,table,col in [('qa_writer','add','jkc_late_amount','recorded'),('qa_lock','freeze','jkc_late_freeze','locked')]:
  q(f'CREATE TRIGGER pause_insert AFTER INSERT ON {table} FOR EACH ROW EXECUTE FUNCTION pause_insert()')
  with ThreadPoolExecutor(max_workers=1) as workers:
   pending=workers.submit(cli,op,fail=True,**(a if op=='add' else lock('during')))
   for _ in range(50):
    if q(f"SELECT count(*) FROM pg_stat_activity WHERE usename='{who}' AND wait_event='PgSleep'")=='1':break
    time.sleep(.01)
   else:raise AssertionError('no overlap')
   q(f'GRANT INSERT({col}) ON {table} TO {who}')
   assert not pending.done()
   pending.result()
   assert q(f'SELECT count(*) FROM {table}')=='0'
   q(f'REVOKE INSERT({col}) ON {table} FROM {who}')
  q(f'DROP TRIGGER pause_insert ON {table}')
 print('PASS in-flight clock privilege enlargement on each INSERT rolls back before commit',flush=True)
 assert cli('current')['status']=='missing'
 now=int(time.time()*1000);prior=dict(key='early',deadline=now+200000)
 frozen=cli('freeze',**prior);assert frozen['status']=='missing'
 cli('freeze',fail=True,key='too_late',deadline=now-1)
 cli('replay',fail=True,key='absent',deadline=now)
 print('PASS missing decision frozen; missed or absent locks denied',flush=True)
 mutations=[
  lambda x:x[0]['data'].update(code='199993'),
  lambda x:x[0]['data'].update(amount=1017.124),
  lambda x:x[0]['data'].update(marketTime='2024-06-13 15:30:00'),
  lambda x:x[0]['data'].update(volume=0),
  lambda x:x[1]['data'].update(volume=0),
  lambda x:x[2]['data']['diff'][1].update(f13=1),
  lambda x:x[2]['data']['diff'][0].update(f297=20240613),
  lambda x:x[2]['data']['diff'][0].update(f124=1718340000),
  lambda x:x[2]['data']['diff'].append(em(CODE,1017.125)),
  lambda x:x[3]['data']['sz'+CODE]['day'][0].__setitem__(2,'1.021'),
  lambda x:x[3]['data']['sz'+CODE]['day'][0].__setitem__(0,'2024-06-13'),
  lambda x:x[3]['data']['sz'+CODE].update(day=[])]
 for f in mutations:
  x=raw();f(x);cli('add',fail=True,**candidate(x))
 for k in ['pin','daily_sha','legacy_sha']:
  z={**a,k:'f'*64}
  if k!='pin':z['pin']=cli('hash',**z)
  cli('add',fail=True,**z)
 for stamps in [[1718350300000]*4,[now+10000000]*4,[1718500200000]*3+[1718501200000]]:
  z={**a,'ms':stamps};z['pin']=cli('hash',**z);cli('add',fail=True,**z)
 z=copy.deepcopy(a);z['raw'][0]='{"code":"0",'+z['raw'][0][1:]
 z['pin']=cli('hash',**z);cli('add',fail=True,**z)
 assert q("SELECT count(*) FROM jkc_late_amount")=='0'
 print('PASS 19 failures: identity, exact amounts, clocks, mismatched preimages, duplicate keys, missing or contradictory data',flush=True)
 q("""CREATE FUNCTION fail_once() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN
 RAISE EXCEPTION 'synthetic failure'; END $$;
 CREATE TRIGGER crash AFTER INSERT ON jkc_late_amount FOR EACH ROW EXECUTE FUNCTION fail_once()""")
 cli('add',fail=True,**a)
 assert original==source() and q('SELECT count(*) FROM jkc_late_amount')=='0'
 q("DROP TRIGGER crash ON jkc_late_amount; DROP FUNCTION fail_once()")
 print('PASS failure after INSERT rolls back, next process can retry')
 from concurrent.futures import ThreadPoolExecutor
 def submit_once(_):
  return cli('add',**a)
 q("CREATE TRIGGER hold_first AFTER INSERT ON jkc_late_amount FOR EACH ROW EXECUTE FUNCTION pause_insert()")
 with ThreadPoolExecutor(max_workers=2) as workers:
  first=workers.submit(submit_once,0)
  for _ in range(45):
   if q("SELECT count(*) FROM pg_stat_activity WHERE usename='qa_writer' AND wait_event='PgSleep'")=='1':break
   time.sleep(.01)
  else:raise AssertionError('expected uncommitted writer')
  during=lock('uncommitted')
  middle=cli('freeze',**during)
  assert not first.done() and middle['status']=='missing'
  blocked=box.run([Path(os.environ['JKC_LATE_DRIVER'])],text=dump(dict(day=DAY,code=CODE,op='add',**a)),check=False,timeout=5)
  assert blocked.returncode==3 and blocked.stderr.strip().splitlines()[-1]=='55P03'
  pair=[first.result(),submit_once(1)]
  print('PASS long competing transaction propagates lock timeout, retry after commit is idempotent')
 q('DROP TRIGGER hold_first ON jkc_late_amount; DROP FUNCTION pause_insert()')
 assert cli('replay',**during)==middle
 print('PASS uncommitted insert excluded on a separate lock login; replay remains missing')
 assert sum(r['inserted'] for r in pair)==1
 print('PASS duplicate receipts; exactly one insert')
 got=next(r for r in pair if r['inserted'])
 assert got['amount']=='1017.125' and got['rounded']=='1017.13' and got['inserted']
 assert not cli('add',**a)['inserted'] and q('SELECT count(*) FROM jkc_late_amount')=='1'
 assert cli('replay',**prior)==cli('freeze',**prior)==frozen
 cli('replay',fail=True,key='early',deadline=prior['deadline']+1)
 later=dict(key='later',deadline=now+210000)
 with ThreadPoolExecutor(max_workers=2) as workers:
  result,duplicate=workers.map(lambda _:cli('freeze',**later),range(2))
 assert result==duplicate
 print('PASS concurrent freeze reuses a single immutable decision')
 assert result['amount']=='1017.125'
 q('GRANT INSERT(recorded) ON jkc_late_amount TO qa_writer; GRANT INSERT(locked) ON jkc_late_freeze TO qa_lock')
 cli('add',fail=True,**a);cli('freeze',fail=True,**later)
 q('REVOKE INSERT(recorded) ON jkc_late_amount FROM qa_writer; REVOKE INSERT(locked) ON jkc_late_freeze FROM qa_lock')
 assert cli('freeze',**later)==result and not cli('add',**a)['inserted']
 print('PASS grant drift denied even for idempotent write paths; revocation restores access')
 print('PASS restart/replay, one supplement, raw precision, positive tie rounding, early missing stays missing')
 for table,change,restore in [('fund_daily','amount=0','amount=NULL'),('fund_daily',"suspension_status='suspended'","suspension_status='trading'"),('fund_daily','volume=9','volume=10'),('trade_calendar','is_trading=false','is_trading=true'),('fund_info',"market='SH'","market='SZ'"),('archive_daily','attempts=2','attempts=3')]:
  q(f'UPDATE {table} SET {change}')
  assert cli('current')['amount'] is None
  cli('add',fail=True,**a)
  q(f'UPDATE {table} SET {restore}')
  assert cli('current')['amount']=='1017.125'
 q("GRANT UPDATE(amount) ON fund_daily TO qa_writer");cli('add',fail=True,**a)
 q("REVOKE UPDATE(amount) ON fund_daily FROM qa_writer")
 other=candidate(raw(1017.126))
 with ThreadPoolExecutor(max_workers=4) as workers:
  mixed=list(workers.map(lambda pkt:cli('add',**pkt),[a,other,a,other]))
 assert sum(row['inserted'] for row in mixed)==1
 print('PASS four concurrent writers, exactly one new insert, bounded serialization retry')
 assert cli('current')['amount'] is None and cli('replay',**later)==result
 q("INSERT INTO jkc_archive_revision VALUES('2024-06-14',1,'synthetic',repeat('a',64),repeat('b',64),'complete',2,2,2,'{}')")
 assert cli('current')['status']=='ineligible'
 assert original==source()
 print('PASS six source changes, excess grant, append-only disagreement, original receipts unchanged and frozen replays stable')
with PG() as box:run(box)
print('PASS isolated PG14 stopped')
