"""Offline receipt-chain lifecycle; test-only C++ clock fixed at 2026-12-30 10:00 Beijing."""
import hashlib,sys,subprocess,tempfile,json,copy
from pathlib import Path
exe=sys.argv[1]
ts=1798596000000
def digest(v):return hashlib.sha256(v.encode()).hexdigest()
def out(v):return json.dumps(v,separators=(',',':'),sort_keys=True)
zero='0'*64
def call(cmd,*args,payload=None,bad=False):
    proc=subprocess.run([exe,cmd,str(root),*map(str,args)],input=payload if isinstance(payload,str) else out(payload),capture_output=True,text=True)
    assert (proc.returncode!=0)==bad,(cmd,proc.returncode,proc.stderr)
    if bad:
        assert not proc.stdout
        return
    return proc.stdout
def write(p,x):
    p.parent.mkdir(exist_ok=True,parents=True)
    p.write_text(out(x))
with tempfile.TemporaryDirectory() as temp:
    t=Path(temp)
    root=t/'funds'
    ls=t/'list';ls.write_text(''.join(str(i)+'\n' for i in range(100000,100200)))
    nv=t/'baseline';nv.write_text('synthetic baseline')
    roster=digest(ls.read_text())
    call('init',ls,nv);call('init',ls,nv)
    assert call('replay')==''
    call('export','20261230',bad=True)
    ident=dict(scope='forward',roster_hash=roster,series=digest('series'))
    policy=dict(**ident,authorized=True,derive=True,display=True,roster_verified=True,
                source='paper',baseline_hash=digest(nv.read_text()),not_before_ms=ts-1000,expires_ms=ts+60000,
                authorization_reference=digest('simulated rights'))
    if len(sys.argv)>2:
        import shutil
        shutil.copytree(Path(sys.argv[2])/'calendar',t/'calendar')
        pins=json.loads((t/'calendar/pins.json').read_bytes())['versions']
        approval=dict(schema='cn.exchange.approval.v1',versions=pins)
    write(root/'policy.json',policy)
    write(t/'selection/identity.json',ident)
    if len(sys.argv)>2:
        call('export','20261230',bad=True)
        write(t/'calendar/approved.json',approval)
        path=t/'calendar/2026.json'
        data=path.read_bytes()
        path.write_bytes(data.replace(b'"2026-12-30":true',b'"2026-12-30":false'))
        call('export','20261230',bad=True)
        path.write_bytes(data)
        write(t/'calendar/approved.json',dict(approval,versions={'2026':digest('not calendar')}))
        call('export','20261230',bad=True)
        write(t/'calendar/approved.json',approval)
    nav=dict(code='100000',date='2026-12-29',type='nav',unit='CNY_per_share',unit_verified=True,
             nav='1.2000',return_pct=0.4,kind='first',confirmed=True,same_unit=True,first_verified=True,
             source_version=digest('nav'),previous_source_version=zero,first_visible_ms=ts-700,effective_ms=ts-700,
             upstream_received_ms=ts-600,upstream_verified_ms=ts-300,proof_hash=digest('proof'),
             action='unknown',action_verified=False,dividend=None,split=None)
    action={**nav,'date':'2026-12-30','type':'actions','kind':'observation','nav':None,'return_pct':None,
            'first_verified':False,'first_visible_ms':None,'source_version':digest('no_action'),'complete':True,
            'action':'none','action_verified':True,'dividend':'0','split':'1','expires_ms':ts+8000}
    def batch(seq,*rows):return dict(source='paper',scope='forward',roster_hash=roster,source_sequence=seq,rows=list(rows))
    for cond in [dict(date='2026-12-27'),dict(code='110000'),dict(nav='0'),dict(nav='1e0'),dict(nav='nan'),
                 dict(nav=1.20),dict(upstream_verified_ms=ts+100),dict(first_visible_ms=ts-500),
                 dict(unit_verified=False),dict(same_unit=False),dict(confirmed=False),dict(private='discard'),
                 dict(type='trade'),dict(kind='revision'),dict(effective_ms=None),dict(date='2027-01-04')]:
        call('ingest',payload=batch(1,{**nav,**cond}),bad=True)
    for cond in [dict(complete=False),dict(expires_ms=ts),dict(action='split'),dict(split='0'),
                 dict(unit_verified=False),dict(same_unit=False),dict(dividend=None),dict(action='unknown')]:
        call('ingest',payload=batch(1,nav,{**action,**cond}),bad=True)
    call('ingest',payload=batch(2,nav),bad=True)
    call('ingest',payload=batch(1,nav,nav),bad=True)
    call('ingest',payload='{"source":"paper",'+out(batch(1,nav))[1:],bad=True)
    assert call('replay')==''
    one=batch(1,nav)
    assert call('ingest',payload=one)==call('ingest',payload=one)
    call('ingest',payload=batch(1,action),bad=True)
    a=json.loads(call('export','20261230'))
    assert 'actions' not in a['funds']['100000']
    assert a['head_sha256']==json.loads(call('replay'))['version']
    if len(sys.argv)>2:
        assert a['calendar_versions']=={'2026':pins['2026']}
        assert a['calendar_approval_sha256']==digest(out(approval))
        assert json.loads(call('replay'))['calendar_versions']==a['calendar_versions']
    assert a['identity_hash']==digest(out(ident)) and a['policy_hash']==digest(out(policy))
    assert a['schema']=='ml07.c5.v1' and a['day']=='20261230' and a['sequence']==1
    assert a['funds']['100000']['anchor']['value']==1.2
    assert a['first'][0]['funds']['100000']['nav']=='1.2000'
    assert a['first'][0]==json.loads(call('first','20261229'))
    archive=t/'inbox'
    write(archive/'000000000001.json',one)
    write(archive/'000000000002.json',batch(2,action))
    assert call('sync',archive).strip()=='2 1'
    assert call('sync',archive).strip()=='2 0'
    rev=dict(nav,kind='revision',nav='1.3000',first_verified=False,first_visible_ms=None,
             previous_source_version=nav['source_version'],source_version=digest('revision'))
    call('ingest',payload=batch(3,rev))
    b=json.loads(call('export','20261230'))
    assert a['first']==b['first'] and b['funds']['100000']['anchor']['value']==1.3
    assert b['funds']['100000']['actions']['verified'] and b['funds']['100000']['actions']['split']==1
    call('ingest',payload=batch(4,rev),bad=True)
    unknown=dict(action,action_verified=False,action='unknown',split=None,dividend=None,
                 previous_source_version=action['source_version'],source_version=digest('unknown'))
    call('ingest',payload=batch(4,unknown))
    assert 'actions' not in json.loads(call('export','20261230'))['funds']['100000']
    later=dict(rev,previous_source_version=rev['source_version'],source_version=digest('next'),same_unit=False)
    for k in [dict(upstream_received_ms=ts-650),dict(effective_ms=ts-701),dict(upstream_verified_ms=ts-350),
              dict(source_version=nav['source_version']),dict(same_unit=0)]:
        call('ingest',payload=batch(5,dict(later,**k)),bad=True)
    call('ingest',payload=batch(5,later))
    latest=json.loads(call('export','20261230'))
    assert '100000' not in latest['funds'] and latest['first']==a['first']
    revisions=[json.loads(line) for line in call('replay').splitlines()]
    assert len(revisions)==5
    for i,x in enumerate(revisions):
        assert x['seq']==i+1 and x['previous_hash']==(revisions[i-1]['version'] if i else zero)
        assert digest(out({k:v for k,v in x.items() if k!='version'}))==x['version']
    research=dict(nav,kind='history',first_verified=False,first_visible_ms=None,confirmed=False,unit_verified=False)
    call('ingest',payload=dict(batch(1,research),scope='research'))
    assert json.loads(call('export','20261230'))['first']==a['first']
    call('export','20261229',bad=True)
    write(t/'selection/identity.json',dict(ident,series=digest('wrong')))
    call('export','20261230',bad=True)
    write(t/'selection/identity.json',ident)
    write(root/'policy.json',dict(policy,display=False))
    call('export','20261230',bad=True)
    write(root/'policy.json',policy)
    write(root/'events/000000000002.json',dict(revisions[1],received_ms=ts-10))
    call('export','20261230',bad=True)
    call('replay',bad=True)
    print('receipt lifecycle and scope checks passed')
