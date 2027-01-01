#!/usr/bin/env python3
"""Isolated test only. Exchange a synthetic envelope with the two real CLIs."""
import copy
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess as sp
import sys


def check(ok):
    if not ok:
        raise AssertionError('takeover integration')


def encode(doc):
    return json.dumps(doc, sort_keys=True, ensure_ascii=False, separators=(',',':')).encode()


def sha(value):
    return hashlib.sha256(value if isinstance(value,bytes) else value.encode()).hexdigest()


path=Path(os.environ['PGHOST'])
check(re.fullmatch(r'/tmp/jkc01-pg\.[a-zA-Z0-9]{8}',str(path)) and path.resolve()==path and
      path.stat().st_uid==os.geteuid() and os.environ['PGPORT']=='25431' and
      os.environ['PGDATABASE']=='postgres' and os.environ['PGUSER']=='jkc_synthetic')
common={k:os.environ[k] for k in ('PATH','PGHOST','PGPORT','PGDATABASE','PGUSER','LD_LIBRARY_PATH')}
common.update(PGAPPNAME='fixture_handoff',PGTZ='Asia/Shanghai',PGCONNECT_TIMEOUT='2')
actor=dict(common, PGUSER='jkc_market_worker',JKC_INGEST_ARCHIVE_ENABLED='0')


def call(args, body=None, *, env=None, success=True):
    x=sp.run(args, input=body, env=env or common, capture_output=True, timeout=12)
    if (x.returncode==0)!=success:
        # Tests use only synthetic inputs, but keep failures in a fixed taxonomy.
        print('unexpected_cli_result',Path(args[0]).name,x.returncode,'expected_ok',success)
        if x.stderr.startswith(b'handoff_rejected=') and re.fullmatch(
                rb'handoff_rejected=[a-z_]+\n',x.stderr):
            print(x.stderr.decode().strip())
        else:
            for stage in (b'cutover',b'preflight',b'writer_scope',b'permission',b'unknown'):
                if stage in x.stderr:print('stage',stage.decode())
        raise AssertionError('cli result')
    return x.stdout.strip()


def sql(text,*,env=None,success=True):
    return call(['psql','-XqAtw','-v','ON_ERROR_STOP=1'],text.encode(),env=env,success=success)


check(sql("SELECT current_setting('server_version_num')::int/10000=14 AND current_database()='postgres'"
          " AND current_user='jkc_synthetic' AND inet_client_addr() IS NULL;")==b't')
gmt=dt.timezone(dt.timedelta(hours=8))
now=dt.datetime.now(gmt).replace(microsecond=0)
day=now.date()
stamp=day.isoformat()
mid=dt.datetime.combine(day,dt.time.min,gmt)
check(mid+dt.timedelta(seconds=10)<now<mid+dt.timedelta(days=1,seconds=-40))
import json,hashlib
def digest(b):return hashlib.sha256(b).hexdigest()
def canonical(o):return json.dumps(o,sort_keys=True,separators=(',',':')).encode()
def ident(o):return digest(canonical(o))
sample_count=20
def seed(day,rev=True):
    codes=[f'{160000+i:06d}' for i in range(1,sample_count+1)]
    original=dict(trade_date=day,expected=sample_count,saved=sample_count-1,price_saved=sample_count-1,partial=True,coverage_ok=True,
       universe=sample_count,excluded={},codes=codes[:-1],zero_codes=[],missing_codes=codes[-1:],pending_info_codes=[])
    evidence=ident([day,'synthetic',codes])
    link=dict(state='manual',missing_codes=codes[-1:],pending_info_codes=[],expected=sample_count,saved=sample_count-1,receipt_hash=ident(original))
    rec=dict(trade_date=day,revision=1,batch_id='qa-'+day,state='complete',verified=True,expected=sample_count,saved=sample_count,
         expected_codes=codes,price_saved=sample_count-1,codes=codes,zero_codes=codes[-1:],zero_evidence={codes[-1]:{'synthetic':True}},missing_codes=[],universe=sample_count,excluded={},
         legacy=link,fingerprint=evidence,pure_nav_trading=[],pending_info=[],reasons={},reviewed_excerpt={},reason='')
    q=f"""INSERT INTO archive_daily(trade_date,due_at,state,run_id,dispatches,attempts,updated_at,expected,saved,receipt)
          VALUES('{day}',date '{day}'+interval '32 hours 30 minutes','manual','qa-{day}',3,3,date '{day}'+interval '32 hours 51 minutes',{sample_count},{sample_count-1},'{canonical(original).decode()}'::jsonb);"""
    if rev:q+=f"""
       INSERT INTO jkc_archive_revision(trade_date,revision,batch_id,request_hash,evidence_hash,state,expected,price_saved,saved,receipt,recorded_at)
       VALUES('{day}',1,'qa-{day}','{ident([day,"request"])}','{evidence}','complete',{sample_count},{sample_count-1},{sample_count},'{canonical(rec).decode()}'::jsonb,date '{day}'+interval '32 hours 55 minutes');"""
    return q

prev,older=sql(f"SELECT trade_date FROM trade_calendar WHERE trade_date<'{stamp}' AND is_trading ORDER BY trade_date DESC LIMIT 2").decode().splitlines()
sql(f"""
SET TIME ZONE 'Asia/Shanghai';
INSERT INTO archive_activation VALUES(true,'{older} 10:00+08');
{seed(older)}
{seed(prev)}
UPDATE archive_daily SET state='running' WHERE trade_date='{prev}';
INSERT INTO job_log(job_name,status,started_at,finished_at)
VALUES ('fetch_nav','success',clock_timestamp()-interval '2 minutes',clock_timestamp()-interval '1 minute');
INSERT INTO fund_info(code,name,market) VALUES ('160001','合成一','SZ'),('510001','合成二','SH');
INSERT INTO fund_category VALUES('160001','LOF'),('510001','ETF');
INSERT INTO fund_daily(code,trade_date,open,high,low,close,volume,amount,nav,nav_type,nav_date,data_source)
 SELECT code,'{prev}',1,1,1,1,150,150,1,'confirmed','{prev}','tencent_kline' FROM fund_info;
""")
watermark=int(sql('SELECT max(id) FROM job_log;'))
check(watermark==1)
worker=path/'worker'
review=path/'handoff'
plan=json.loads(call([worker,'--takeover-plan',stamp],env=actor))
legacy=sha('synthetic-legacy')
worker_hash=sha(worker.read_bytes())
stop=now-dt.timedelta(seconds=4)
checked=now-dt.timedelta(seconds=1)
expiry=min(now+dt.timedelta(seconds=160),mid+dt.timedelta(days=1,seconds=-1))
mapping={'scan':'scan_codes','info':'fetch_info','holdings':'fetch_holdings','nav':'fetch_nav',
         'maintenance':'slow_query','realtime':'fetch_realtime','estimate':'est_nav',
         'save_estimate':'save_est_nav','history':'fetch_kline'}
async_jobs={'info','holdings','nav','realtime','history'}
slots=[]
for job in plan['planned']:
    k=job['kind']
    if k not in mapping or not mid+dt.timedelta(seconds=job['slot'])<=stop<dt.datetime.fromisoformat(job['deadline']):
        continue
    count=int(k in async_jobs)
    slots.append(dict(day=stamp,kind=k,slot=job['slot'],legacy_kind=mapping[k],observed_at=checked.isoformat(),
        state='complete',started=1,published=count,acked=count,committed=1,failed=0,pending=0,conflicts=0,
        window_complete=True,scope_verified=True,retry_safe=False,scheduler_sha256=sha(encode(job)),
        settlement_sha256=sha(encode(['synthetic','committed',job]))))
evidence=dict(schema='jkc.operator.handoff.v2',day=stamp,timezone='Asia/Shanghai',plan_sha256=plan['plan_sha256'],
    legacy_release_sha256=legacy,worker_sha256=worker_hash,stopped_at=stop.isoformat(),
    checked_at=checked.isoformat(),expires_at=expiry.isoformat(),
    stop=dict(legacy_log_id=watermark,inactive=True,restart_blocked=True,capture_complete=True,old_processes=0,new_processes=0,
         inflight=0,pending=0,stream_length=0,writers=0,unresolved_dispatch=0,writer_locked=False,pg_busy=0,
         receipts_conflicting=0,unit_sha256=sha('synthetic-unit'),queue_sha256=sha('synthetic-queue'),
         database_sha256=sha('synthetic-state')),
    protected_days=[dict(day=older,legacy_state='manual',legacy_sha256=sha('synthetic-old'),
                         revision_count=1,revision_sha256=sha('synthetic-revision')),
                    dict(day=prev,legacy_state='manual',legacy_sha256=sha('synthetic-new'),
                         revision_count=1,revision_sha256=sha('synthetic-second'))],slots=slots)


def operator(kind,fields,accept=True):
    raw=encode(dict(plan=plan,evidence=fields))
    return call([review,kind,sha(raw),plan['plan_sha256'],legacy,worker_hash,older,prev],raw,success=accept)


def transfer(packet, mode='read', accept=True, digest=None, armed=False, archive=False):
    env=dict(actor,JKC_INGEST_ENABLED=str(int(armed)),JKC_INGEST_ARCHIVE_ENABLED=str(int(archive)))
    cmd=[worker,'--takeover',stamp]
    if mode=='write':
        cmd.extend(['--apply','--expect',digest or sha(packet)])
    result=call(cmd,packet,env=env,success=accept)
    if accept:return json.loads(result)


def state():
    return sql("SELECT (SELECT count(*) FROM jkc_ingest_cutover),(SELECT count(*) FROM jkc_ingest_job),"
               "(SELECT count(*) FROM jkc_ingest_job WHERE state='retained' AND attempt=0 AND "
               " result->>'reason'='legacy_owner'),(SELECT count(*) FROM jkc_ingest_attempt),"
               "(SELECT count(*) FROM jkc_archive_revision);")


def lineage():
    return sha(sql("SELECT to_jsonb(r) FROM archive_daily r ORDER BY trade_date;"
                  "SELECT to_jsonb(r) FROM jkc_archive_revision r ORDER BY trade_date,revision;"
                  "SELECT to_jsonb(d) FROM fund_daily d ORDER BY code,trade_date;"))


operator('--review',dict(evidence,stop=dict(evidence['stop'],writers=1)),False)
operator('--emit',dict(evidence,stop=dict(evidence['stop'],pending=1)),False)
operator('--emit',dict(evidence,protected_days=[evidence['protected_days'][0]]),False)
packet=operator('--emit',evidence)
summary=json.loads(operator('--review',evidence))
check(summary['legacy_log_id']==watermark and json.loads(packet)['legacy_log_id']==watermark)
check(json.loads(packet)['schema']=='jkc.worker.cutover.v2')
check(sha(packet)==summary['packet_sha256'] and summary['slots']==len(slots))
transfer(packet,accept=False)
transfer(packet,'write',False,armed=True)
empty=b'0|0|0|0|2'
check(state()==empty)
sql(f"UPDATE archive_daily SET state='manual' WHERE trade_date='{prev}';")
old=lineage()

def exercise_legacy_guard():
    """Evidence only. Do not use the same database for real work or recovery."""
    signals=('scan_codes','fetch_info','fetch_info_queued','fetch_info_priority','fetch_holdings',
        'fetch_holdings_queued','fetch_realtime','fetch_realtime_queued','fetch_nav','fetch_nav_queued',
        'nav_order_v2','fetch_kline','fetch_kline_queued','fetch_zero','close_zero_v1','daily_save',
        'daily_save_dispatch','slow_query','est_nav','est_nav_slice','est_nav_confirmed',
        'est_nav_slice_confirmed','save_est_nav','save_est_nav_confirmed','check_partitions',
        'check_calendar','calendar','manual_update','nav_order_floor_v2',
             'sync_calendar','ops/cache-clear','ops/mv-refresh','exec','backup_pg','backup_check')
    tested={}
    def outcome(name,k, *, shift=2, late=False, noise=0, tz='Asia/Shanghai'):
        assert k in signals and tz in ('Asia/Shanghai','UTC','Europe/London')
        later=stop+dt.timedelta(seconds=shift)
        start=stop-dt.timedelta(minutes=2) if late else later
        # No production-like message strings, fields or names beyond job identifiers.
        sql(f"""
           SET TIME ZONE '{tz}';
           INSERT INTO job_log(job_name,status,started_at,finished_at)
             VALUES('{k}','success','{start.isoformat()}'::timestamptz,'{later.isoformat()}'::timestamptz);
           INSERT INTO job_log(job_name,status,started_at,finished_at)
             SELECT 'synthetic_other','success',clock_timestamp(),clock_timestamp()
              FROM generate_series(1,{noise});""")
        proc=sp.run([worker,'--takeover',stamp],input=packet,env=dict(actor,PGTZ=tz),
                    capture_output=True,timeout=6)
        tested[name]='accepted' if not proc.returncode else (
            'blocked' if b'cutover_legacy_resumed' in proc.stderr+proc.stdout else 'unexpected')
        check(state()==empty and lineage()==old)
        sql(f"DELETE FROM job_log WHERE id>{watermark}")
    for k in signals:outcome(k,k)
    outcome('same_second','slow_query',shift=0)
    outcome('same_second_UTC','fetch_nav_queued',shift=0,tz='UTC')
    outcome('prior_start_late_finish','close_zero_v1',late=True)
    outcome('noise128','est_nav',noise=128)
    outcome('noise512_utc','fetch_info_queued',noise=512,tz='UTC')
    outcome('offset_zone','daily_save_dispatch',tz='Europe/London')
    outcome('backdated_after_watermark','slow_query',shift=-60)
    outcome('backdated_after_watermark_UTC','manual_update',shift=-25,tz='UTC',noise=72)
    for name in ('fetch_nav','fetch_zero'):
        sql(f"UPDATE job_log SET job_name='{name}',finished_at='{stop.isoformat()}'::timestamptz WHERE id={watermark};")
        transfer(packet,accept=False)
        transfer(packet,'write',accept=False,armed=True)
        check(state()==empty and lineage()==old)
    sql(f"UPDATE job_log SET job_name='fetch_nav',finished_at=started_at WHERE id={watermark};")
    transfer(packet)
    expected={k:'blocked' for k in tested}
    expected['backup_pg']=expected['backup_check']='accepted'
    failures={k:v for k,v in tested.items() if v!=expected[k]}
    print(json.dumps(dict(synthetic=True,checks=len(tested),failed=len(failures),exceptions=failures),sort_keys=True))
    check(not failures)


if len(sys.argv)==2 and sys.argv[1]=='--legacy-signals':
    exercise_legacy_guard()
    sys.exit(0)
check(len(sys.argv)==1)

for bad_log_id in (0,watermark+1,2**63,None,-1,1.0,False):
    wrong=dict(json.loads(packet),legacy_log_id=bad_log_id)
    transfer(encode(wrong),accept=False)
    transfer(encode(wrong),'write',accept=False,armed=True)
missing=json.loads(packet)
del missing['legacy_log_id']
transfer(encode(missing),accept=False)
transfer(encode(dict(json.loads(packet),schema='jkc.worker.cutover.v1')),accept=False)
check(state()==empty and lineage()==old)
preview=transfer(packet)
check(preview['state']=='reviewed' and preview['packet_sha256']==sha(packet) and not preview['archive_enabled'])
transfer(packet,'write',False)
transfer(packet,'write',False,armed=True,archive=True)
transfer(packet,'write',False,armed=True,digest='0'*64)
bad=json.loads(packet)
bad['plan_sha256']='1'*64
transfer(encode(bad),'write',False,armed=True)
transfer(packet+b'\n','write',False,digest=sha(packet),armed=True)
check(state()==empty and lineage()==old)
receipt=transfer(packet,'write',True,armed=True)
check(int(sql('SELECT legacy_log_id FROM jkc_ingest_cutover'))==watermark)
check(receipt['state']=='settled' and receipt['packet_sha256']==sha(packet))
replay=transfer(packet,'write',True,armed=True)
check(replay['state']=='idempotent' and replay['packet_sha256']==sha(packet))
other=copy.deepcopy(evidence)
other['stop']['database_sha256']=sha('different-legacy-audit')
transfer(operator('--emit',other),'write',False,armed=True)
for q in ('UPDATE jkc_ingest_cutover SET checked_at=checked_at;',
          'DELETE FROM jkc_ingest_cutover;','TRUNCATE jkc_ingest_cutover;'):
    sql(q, env=actor, success=False)
# Completed legacy items are retained. Other unexpired and later jobs stay ready.
# Derive expected keys from the worker's own plan and the registration instant.
registered=int(sql("SELECT floor(extract(epoch FROM imported_at))::bigint FROM jkc_ingest_cutover;"))
active={(j['kind'],j['slot']) for j in plan['planned'] if j['kind']!='archive' and
        dt.datetime.fromisoformat(j['deadline']).timestamp()>registered}
legacy_keys={(r['kind'],r['slot']) for r in slots}
seen=json.loads(sql("SELECT json_agg(json_build_array(kind,slot,state,attempt)) FROM jkc_ingest_job;")) or []
check(len(seen)==len(active|legacy_keys))
check({(kind,slot) for kind,slot,_,_ in seen}==active|legacy_keys)
check(all(attempt==0 and status==('retained' if (kind,slot) in legacy_keys else 'ready')
          for kind,slot,status,attempt in seen))
check(state()==f'1|{len(seen)}|{len(slots)}|0|2'.encode() and lineage()==old)
check(sql("SELECT count(*) FROM jkc_ingest_job WHERE kind='archive';")==b'0')
print('PASS local CLI reader, review, unresolved prior, disabled arm, archive disabled,'
      ' hash mismatch, single settlement, replay, conflict, append-only ACL and old ancestry;'
      ' synthetic_retained='+str(len(slots))+' ready='+str(len(seen)-len(slots)))
