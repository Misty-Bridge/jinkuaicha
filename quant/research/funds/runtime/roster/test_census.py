"""No network. Synthetic trusted-candidate inputs only; never signs or activates a list."""
from pathlib import Path
from datetime import datetime
import json,hashlib,sys,tempfile,subprocess,copy

def digest(b):return hashlib.sha256(b).hexdigest()
def h(s):return digest(s.encode())
def call(inp,exit=0,wrong_pin=False):
    raw=inp if isinstance(inp,bytes)else json.dumps(inp,separators=(',',':'),sort_keys=True).encode()
    path.write_bytes(raw)
    q=subprocess.run([sys.argv[1],str(path),h('wrong') if wrong_pin else digest(raw)],capture_output=True)
    assert q.returncode==exit,(q.returncode,q.stderr)
    if exit==2:assert not q.stdout;return
    data=json.loads(q.stdout)
    assert data['input_sha256']==digest(raw) and not data['authorized'] and not data['pit']
    if exit==3:assert not data['size_review_passed'] and 'roster_sha256'not in data
    return data

base='2024-09-30';recent='2024-12-31'
known=int(datetime.fromisoformat('2025-01-02T09:00:00+08:00').timestamp()*1000)
def initial():
    a=dict(schema='fund.census.v1',valuation_day=base,roster_day=recent,known_by_ms=known,
           as_at=[],current=[],values={},cross={},reports={},exceptions={})
    for j,board in enumerate(['ETF','LOF']):
        for i,market in enumerate(['sh','sz']):
            rows=[]
            for n in range(53):
                code=str((500000 if i==0 else 100000)+j*100+n)
                rows.append(dict(code=code,shares=3000000-10000*(n*2+i)))
                a['values'][code]=dict(day=base,class_code=code,nav='1.0000',unit='CNY_per_share',
                                       source_version=h('nav'),received_ms=known)
                a['cross'][code]=dict(a['values'][code],source_version=h('other'+code))
                a['reports'][code]=dict(day=base,class_code=code,reported_on='2024-10-27',
                                        source_version=h('filing'+code),received_ms=known)
            for group,day in [('as_at',base),('current',recent)]:
                a[group].append(dict(day=day,market=market,board=board,rows=copy.deepcopy(rows),
                                     reported_count=len(rows),unit='listed_shares',
                                     source_version=h(group+market+board),received_ms=known))
    return a

with tempfile.TemporaryDirectory()as t:
    path=Path(t)/'candidate.json'
    inp=initial();q=call(inp)
    assert q==call(inp) and q['initial_count']==q['current_count']==212
    etf=q['boards']['ETF'];lof=q['boards']['LOF']
    assert etf['codes'][0]=='500000' and etf['codes'][-1]=='100049' and len(lof['codes'])==100
    assert etf['top_and_margin'][99]['worst_rank']==100
    assert q['roster_sha256']==h(''.join(c+'\r\n'for c in etf['codes']+lof['codes']))
    call(inp,2,True)
    call(b'{"key":0,"key":1}',2)
    for key,bad in [('unit','million_shares'),('market','hk'),('day',recent),('reported_count',52),
                    ('received_ms',known+1),('source_version','0'*64)]:
        x=initial();x['as_at'][0][key]=bad;call(x,2)
    for key,bad in [('day',recent),('class_code','100001'),('unit','aggregate'),('nav','0.0000'),
                    ('nav','1e2'),('nav',1),('nav','1.00001'),('nav','01.0'),('nav','1.2.3')]:
        x=initial();x['values']['500000'][key]=bad;call(x,2)
    x=initial();del x['values']['500000']
    assert call(x,3)['boards']['ETF']['unresolved_active_codes']==['500000']
    x=initial();del x['cross']['500000']
    assert call(x,3)['boards']['ETF']['missing_crosschecks']==['500000']
    x=initial();x['cross']['500000']['source_version']=h('nav')
    call(x,3)
    x=initial();x['cross']['500001']['nav']='1.0001'
    call(x,3)
    x=initial();del x['reports']['500001'];call(x,3)
    x=initial();x['reports']['500002']['reported_on']=base;call(x,2)
    x=initial();x['as_at'][0]['rows'][0]['code']='500001';call(x,2)
    x=initial();x['as_at'][0]['rows'][0]['shares']=10000000000000
    x['values']['500000']['nav']='999999.9999';call(x,2)
    x=initial();x['as_at'][0]['rows'][50]['shares']=x['as_at'][1]['rows'][49]['shares']
    ta=call(x,3)['boards']['ETF']
    assert not ta['conditional_boundary_separated'] and ta['top_and_margin'][99]['code']=='100049'
    assert ta['top_and_margin'][99]['worst_rank']==101 and ta['top_and_margin'][100]['best_rank']==100
    x=initial();x['current'][0]['rows'][0]['code']='599999'
    assert call(x,3)['absence_without_evidence']==['500000']
    x['exceptions']['500000']=dict(kind='delisted',effective_day='2024-11-01',source_version=h('delisted'),received_ms=known)
    moved=call(x)
    assert moved['not_in_current']==['500000'] and moved['outside_base']==['599999']
    x=initial();x['exceptions']['500000']=dict(kind='delisted',effective_day='2024-11-01',source_version=h('delisted'),received_ms=known)
    call(x,2)
    x=initial();x['roster_day']='2024-12-29';call(x,2)
    x=initial();x['as_at'].pop();call(x,2)
    print('census review passed, no approval or activation')
