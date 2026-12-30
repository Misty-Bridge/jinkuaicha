"""Only offline synthetic fixtures. A production binary has no test clock or 2023 override."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from datetime import datetime

def digest(x):
    return hashlib.sha256(x.encode()).hexdigest()

def dump(x):
    return json.dumps(x,sort_keys=True,separators=(',',':'))

def put(path,doc):
    path.parent.mkdir(parents=True,exist_ok=True)
    path.write_text(dump(doc))

def time_ms(d,h=10):
    return int(datetime.fromisoformat(f'{d}T{h:02d}:00:00+08:00').timestamp()*1000)

def ymd(d):
    return d.replace('-','')

def check(path,exe,friday,off,next_open,second_open,with_calendar):
    root=path/'funds'
    clock=time_ms(next_open)
    def run(command,*args,obj=None,fail=False):
        s=subprocess.run([exe,command,str(root),*map(str,args)],capture_output=True,text=True,input=dump(obj),
                         env={**os.environ,'FUND_SYNTHETIC_CLOCK_MS':str(clock)})
        assert s.returncode==(2 if fail else 0),(command,s.returncode,s.stderr)
        if fail:assert s.stdout==''
        return s.stdout

    path.mkdir()
    roster=path/'list'
    roster.write_text(''.join(str(i)+'\n' for i in range(100000,100200)))
    baseline=path/'history';baseline.write_text('offline only')
    rh=digest(roster.read_text())
    run('init',roster,baseline)
    ident=dict(scope='forward',roster_hash=rh,series=digest('synthetic series'))
    policy=dict(**ident,authorized=True,derive=True,display=True,roster_verified=True,
                source='test',baseline_hash=digest(baseline.read_text()),
                not_before_ms=time_ms(friday,0),expires_ms=time_ms(second_open,23),
                authorization_reference=digest('synthetic approval'))
    put(root/'policy.json',policy)
    put(path/'selection/identity.json',ident)
    if with_calendar:
        shutil.copytree(Path(sys.argv[3])/'calendar',path/'calendar')
        pins=json.loads((path/'calendar/pins.json').read_bytes())['versions']
        approval=dict(schema='cn.exchange.approval.v1',versions=pins)
        put(path/'calendar/approved.json',approval)

    seq=0
    def ingest(*rows,fail=False):
        nonlocal seq
        msg=dict(scope='forward',source='test',roster_hash=rh,source_sequence=seq+1,rows=list(rows))
        result=run('ingest',obj=msg,fail=fail)
        if not fail:
            assert result==run('ingest',obj=msg)
            seq+=1
            assert int(result.split()[0])==seq
    def export(d):
        return json.loads(run('export',ymd(d)))
    def row(day,code,tag):
        return dict(code=code,type='nav',date=day,unit='CNY_per_share',unit_verified=True,
                    nav='1.2345',return_pct=None,kind='first',confirmed=True,same_unit=True,first_verified=True,
                    source_version=digest(tag),previous_source_version='0'*64,proof_hash=digest('fixture '+tag),
                    effective_ms=clock-9000,first_visible_ms=clock-9000,upstream_received_ms=clock-6000,
                    upstream_verified_ms=clock-3000,action='unknown',action_verified=False,dividend=None,split=None)
    def actions(d,c):
        return dict(row(d,c,'action'+d+c),type='actions',kind='observation',first_verified=False,
                    first_visible_ms=None,nav=None,action='none',action_verified=True,complete=True,
                    dividend='0',split='1',expires_ms=clock+60000)

    a,b='100000','100001'
    clock=time_ms(off,19)
    open_nav=dict(row(friday,a,'just prior'),return_pct=-0.05)
    ingest(open_nav,dict(open_nav,code=b))
    assert not export(off)['funds']
    closed=dict(row(off,a,'calendar value'),nav='1.2344')
    for bad in [dict(session=True),dict(session=0),dict(return_pct=0),dict(return_pct=-0.01),
                dict(action='none'),dict(dividend='0'),dict(split='1'),dict(complete=True),
                dict(action_verified=True),dict(unit_verified=False),dict(confirmed=False),dict(expires_ms=clock+10),
                dict(unit='CNY'),dict(effective_ms=None),dict(kind='observation',first_verified=False,first_visible_ms=None,
                                                   confirmed=False)]:
        ingest(dict(closed,**bad),fail=True)
    ingest(actions(off,a),fail=True)
    assert len(run('replay').splitlines())==1
    ingest(closed)
    event=json.loads(run('replay').splitlines()[-1])
    assert event['rows'][0]['session'] is False and event['rows'][0]['return_pct'] is None
    assert event['rows'][0]['first_verified'] and event['rows'][0]['source_version']==closed['source_version']
    x=export(off)
    assert not x['funds'] and x['blocked'][a]=='non_session_nav_unaligned'
    assert x['latest_nav'][a]==dict(day=ymd(off),nav='1.2344',value=1.2344,session=False,same_unit=True,
                                    unit='CNY_per_share',version=closed['source_version'],effective_ms=clock-9000,
                                    received_ms=clock,validated_ms=clock)
    assert [q['day'] for q in x['first']]==[ymd(friday)]
    run('first',ymd(off),fail=True)

    clock=time_ms(next_open)
    ingest(actions(next_open,a),actions(next_open,b))
    x=export(next_open)
    assert a not in x['funds'] and x['blocked'][a]=='non_session_nav_unaligned'
    assert x['funds'][b]['anchor']['day']==ymd(friday) and x['funds'][b]['actions']['verified']
    assert x['latest_nav'][b]['session'] is True and x['latest_nav'][a]['day']==ymd(off)
    assert [q['day'] for q in x['first']]==[ymd(friday)]
    assert json.loads(run('first',ymd(friday)))==x['first'][0]
    if with_calendar:
        assert x['calendar_versions']=={y:pins[y]for y in ('2026','2027')}
        put(path/'calendar/approved.json',dict(approval,versions={'2027':pins['2027']}))
        run('export',ymd(next_open),fail=True)
        put(path/'calendar/approved.json',approval)

    def revise(original,tag,**kwargs):
        return dict({**original,'kind':'revision','first_verified':False,'first_visible_ms':None,
                     'source_version':digest(tag),'previous_source_version':original['source_version'],
                     'effective_ms':clock-2000,'upstream_received_ms':clock-1000,'upstream_verified_ms':clock-500},
                    **kwargs)
    # Publication order may differ from valuation order. A late older revision cannot hide a Sunday.
    ingest(revise(open_nav,'older',nav='1.2400'))
    assert export(next_open)['latest_nav'][a]['day']==ymd(off)
    correction=revise(closed,'correction',nav='1.1999',same_unit=False)
    ingest(correction)
    x=export(next_open)
    assert x['latest_nav'][a]['value']==1.1999 and not x['latest_nav'][a]['same_unit'] and a not in x['funds']
    withdrawn=revise(correction,'withdrawn',confirmed=False)
    ingest(withdrawn)
    x=export(next_open)
    assert a not in x['latest_nav'] and a not in x['funds'] and x['blocked'][a]=='nav_unverified'
    ingest(revise(withdrawn,'restored',same_unit=True,confirmed=True))
    x=export(next_open)
    assert x['latest_nav'][a]['session'] is False and a not in x['funds']
    clock=time_ms(next_open,20)
    following=dict(row(next_open,a,'following'),nav='1.2100',return_pct=None)
    ingest(dict(following,session=False),fail=True)
    ingest(following)
    x=export(next_open)
    assert x['latest_nav'][a]['session'] is True and x['blocked'][a]=='newer_session_nav' and a not in x['funds']
    assert [q['day']for q in x['first']]==[ymd(friday),ymd(next_open)]
    clock=time_ms(second_open)
    ingest(actions(second_open,a))
    x=export(second_open)
    assert x['funds'][a]['anchor']['day']==ymd(next_open) and x['funds'][a]['actions']['verified']
    assert a not in x['blocked'] and b not in x['funds']
    print('verified',friday,off,next_open,second_open,'calendar',with_calendar,'events',seq)

with tempfile.TemporaryDirectory()as tmp:
    t=Path(tmp)
    check(t/'2023',sys.argv[1],'2023-12-29','2023-12-31','2024-01-02','2024-01-03',False)
    check(t/'2024',sys.argv[1],'2024-06-28','2024-06-30','2024-07-01','2024-07-02',False)
    for i in ('01','02','03'):
        check(t/('2027-'+i),sys.argv[2],'2026-12-31','2027-01-'+i,'2027-01-04','2027-01-05',len(sys.argv)>3)
