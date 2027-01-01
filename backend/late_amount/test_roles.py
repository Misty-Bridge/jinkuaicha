"""Only the temporary Unix socket cluster. No real collectors, mail, web or original data."""
import hashlib
import json
import os
from pathlib import Path
import sys
import time

assert __debug__ and sys.flags.isolated and sys.dont_write_bytecode
assert [line.split(':')[0].strip() for line in Path('/proc/net/dev').read_text().splitlines() if ':' in line] == ['lo']
root = Path(os.environ['JKC_BACKEND'])
sys.path.insert(0, str(root/'tests'))
from isolation import Sandbox


class PG(Sandbox):
    def start_redis(self):
        pass


def encode(item):
    return json.dumps(item, separators=(',', ':'), sort_keys=True)


def digest(s):
    return hashlib.sha256(s.encode()).hexdigest()


def source(day, code, control, preimage):
    # Compute the trusted fixture manifest independently of the C++ fingerprint function.
    def official(symbol):
        return {'code':'0','datetime':day+' 15:30','data':dict(
            code=symbol,name='Synthetic'+symbol,marketTime=day+' 15:30:00',
            now='1.020',open='1.000',high='1.040',low='0.980',volume=10,amount=1017.125 if symbol==code else 1000)}

    def quote(symbol):
        return dict(f12=symbol,f13=0,f14='Synthetic'+symbol,f2=1020,f5=10,
                    f6=1017.125 if symbol==code else 1000,f124=1718350200,f297=20240614)

    bodies = [official(code), official(control), dict(rc=0,data=dict(diff=[quote(code),quote(control)])),
              dict(code=0,data={'sz'+code:dict(qt={'sz'+code:['51','Synthetic',code]},
                   day=[[day,'1.000','1.020','1.040','0.980','10.0']])})]
    names = ['szse','control_szse','eastmoney','tencent_kline']
    versions = [digest('synthetic-'+name) for name in names]
    raw = [encode(body) for body in bodies]
    ms = [1718500200000+i for i in range(4)]
    manifest = dict(version='late-sz-etf-1',market='SZ',board='ETF',unit='CNY/lots',
                    day=day,code=code,control=control,**preimage,sources={
                        name:dict(received_ms=ms[i],body_sha=digest(raw[i]),collector_sha=versions[i])
                        for i,name in enumerate(names)})
    return dict(control=control,**preimage,ms=ms,raw=raw,versions=versions,pin=digest(encode(manifest)))


def run(box):
    for p in [root/'storage/schema.sql',root/'storage/archive.sql',Path(__file__).with_name('schema.sql')]:
        box.sql(p.read_text())
    box.sql("""
        REVOKE CREATE ON SCHEMA public FROM PUBLIC;
        CREATE ROLE qa_writer LOGIN NOINHERIT;
        CREATE ROLE qa_lock LOGIN NOINHERIT;
        CREATE ROLE qa_late LOGIN NOINHERIT;
        GRANT SELECT ON trade_calendar,fund_info,fund_category,archive_daily,fund_daily,
          jkc_archive_revision,jkc_late_amount TO qa_writer,qa_lock,qa_late;
        GRANT SELECT ON jkc_late_freeze TO qa_lock,qa_late;
        GRANT INSERT(fingerprint,day,code,legacy_sha,daily_sha,raw_cny,first_received,proof)
          ON jkc_late_amount TO qa_writer;
        GRANT INSERT(run_key,day,code,deadline_ms,result) ON jkc_late_freeze TO qa_lock;
        INSERT INTO trade_calendar VALUES('2024-06-14',true);
        INSERT INTO fund_info(code,name,market) VALUES('199991','Synthetic','SZ');
        INSERT INTO fund_category VALUES('199991','ETF');
        INSERT INTO fund_daily(code,trade_date,open,high,low,close,volume,nav_date,nav,nav_type,data_source)
          VALUES('199991','2024-06-14',1,1.04,0.98,1.02,10,'2024-06-14',1,'confirmed','tencent_kline');
        INSERT INTO archive_daily(trade_date,due_at,state,run_id,attempts,expected,saved,receipt)
          VALUES('2024-06-14','2024-06-15 08:30','manual','fixture',3,2,1,
            '{"codes":["199993"],"missing_codes":["199991"]}');
    """)
    day, code = '2024-06-14', '199991'
    reader, driver = os.environ['JKC_LATE_READER'], os.environ['JKC_LATE_DRIVER']

    def call(role, op, fail=False, **fields):
        env = box.runtime(role)
        env.pop('PGOPTIONS',None)
        if op in ('add','freeze'):
            args = [driver]
            payload = encode(dict(test_role=role,op=op,day=day,code=code,**fields))
        else:
            args = [reader,op,day,code]
            if fields:
                args.extend([fields['key'],str(fields['deadline'])])
            payload = None
        p = box.run(args, text=payload, env=env, check=False, timeout=6)
        if fail:
            assert p.returncode in (2,3) and not p.stdout,(role,op)
            return
        assert p.returncode == 0,(role,op)
        return json.loads(p.stdout)

    def original():
        return box.sql("SELECT to_jsonb(a)::text,to_jsonb(d)::text FROM archive_daily a,fund_daily d")
    initial = original()
    base = call('qa_late','inspect')
    data = source(day,code,'199992',base)
    early = dict(key='absent',deadline=int(time.time()*1000)+180000)
    late = dict(early,key='present')
    assert call('qa_late','current')['status']=='missing'
    call('qa_late','add',True,**data)
    call('qa_lock','add',True,**data)
    call('qa_writer','freeze',True,**early)
    call('qa_late','freeze',True,**early)
    call('qa_writer','current',True)
    call('qa_lock','current',True)
    assert call('qa_lock','freeze',**early)['status']=='missing'
    bad = {**data,'ms':[v+1 for v in data['ms']]}
    call('qa_writer','add',True,**bad)
    assert call('qa_writer','add',**data)['inserted']
    assert call('qa_late','replay',**early)['status']=='missing'
    assert call('qa_lock','freeze',**late)['amount']=='1017.125'
    for r in (call('qa_late','current'),call('qa_late','replay',**late)):
        assert r['amount']=='1017.125' and 'proof' not in r and r['archive_changed'] is False
    call('qa_late','replay',True,**dict(late,deadline=late['deadline']+1))
    call('qa_late','write',True)
    assert original()==initial
    print('PASS split reader, collector, freeze; independent manifest, role denials, immutable source')


with PG() as box:
    run(box)
