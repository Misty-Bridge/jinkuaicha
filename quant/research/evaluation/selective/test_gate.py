"""Offline V3 tests using stdlib only. Creates synthetic files in a caller-specified fresh path."""
import csv
import datetime as dt
import math
from decimal import Decimal
from pathlib import Path
import subprocess
import sys

from prepare import read, save


def check(a,b,eps=2e-8):
    if b is None: assert math.isnan(float(a))
    else: assert math.isclose(float(a),b,abs_tol=eps), (a,b)


def quant(x,p):
    return sorted(x)[(len(x)*p+99)//100-1] if len(x)>=60 else None


def run(program,cwd,*args,fail=False):
    p=subprocess.run([program,*map(str,args)],cwd=cwd,capture_output=True,text=True)
    assert (p.returncode!=0)==fail, (p.args,p.stdout,p.stderr)
    if not fail and p.stdout:print(p.stdout.strip())


def fixture(folder, binary):
    folder.mkdir()
    # 130 base forecasts; the oldest is released late, six records are never
    # accepted by the public selector, revisions cannot replace earlier data.
    days=[dt.date(2021,1,4)+dt.timedelta(days=i) for i in range(142)]
    events=[]
    for i,d in enumerate(days[:130]):
        t=days[130] if i==0 else days[i+1]
        events.append(('100001',d.strftime('%Y%m%d150500'),t.strftime('%Y%m%d080000'),
                       'v0',999 if i==0 else (i%2*2-1)*(i+1),1000+i,int(i%23!=0)))
    events.extend([('100001',days[25].strftime('%Y%m%d150500'),days[110].strftime('%Y%m%d100000'),'v2',1e8,1e8,1),
                   ('100001',days[80].strftime('%Y%m%d150500'),days[81].strftime('%Y%m%d080000'),'v1',1e8,1e8,1)])
    trials=[]
    for j,(i,hh,price) in enumerate([(60,'075959','1.0100'),(60,'080000','1.000'),
            (63,'150500',''),(65,'150500','1.3'),(119,'150500','0.9800'),
            (129,'150500','1.0000000000000000001'),(130,'080000','1.05'),(131,'150500','1.05')]):
        trials.append((j,'100001',days[i].strftime('%Y%m%d')+hh,'1.000000','0.993','1.007',price))
    # Reverse physical ordering: eligibility follows first release, never file order.
    save(folder/'errors.csv','code decision visible version signed_bp anchor_bp gave'.split(),reversed(events))
    save(folder/'points.csv','id code asof cls lo hi price'.split(),trials)
    run(binary,folder,'errors.csv','points.csv','out08.csv')
    exp=[]
    for r in read(folder/'points.csv'):
        known={}
        stream=sorted(read(folder/'errors.csv'),key=lambda x:(x['visible'],x['decision'],x['version']))
        for x in stream:
            if x['visible']<=r['asof'] and x['decision']<r['asof']:
                known.setdefault(x['decision'],x)
        old=list(known.values())[-126:]
        z=[float(x['signed_bp']) for x in old]
        anchor=[float(x['anchor_bp']) for x in old]
        q=quant(list(map(abs,z)),90)
        mae=sum(map(abs,z))/len(z) if q is not None else None
        p=Decimal(r['price']) if r['price'] else None
        v=Decimal(r['cls'])
        sign='' if p is None else str(int(p>v)-int(p<v))
        m=abs(math.log(float(p/v)))*1e4 if p else 0
        width=1e4*(math.log(float(r['hi'])) if sign=='1' else -math.log(float(r['lo'])))
        base=q is not None and bool(p) and m>q
        accept=base and m>q+width
        exp.append([r['id'],'ok' if q is not None else 'history_short',len(z),q,quant(anchor,90),
                    mae,quant(z,5),quant(z,95),sign,int(base),int(accept)])
    save(folder/'expected09.csv','id status n q qh mae l h sign base answer'.split(),exp)
    measured=list(read(folder/'out08.csv'))
    assert len(measured)==len(exp)
    for row,want in zip(measured,exp):
        for j,v in enumerate(row.values()):
            if j in (0,1,2,8,9,10):assert v==str(want[j]),(row,want)
            else:check(v,want[j])
    print('delayed, correction, first-known ties, no quote, exact decimal, abstained history: OK')


def panel(folder,build):
    folder.mkdir()
    date=dt.date(2018,7,2)
    cal=[date+dt.timedelta(days=i) for i in range(670) if (date+dt.timedelta(days=i)).weekday()<5]
    codes=['10000'+str(i) for i in range(8)]
    save(folder/'codes.csv',['code','board'],[(c,'ETF') for c in codes])
    save(folder/'scope.csv',['code','board','rank','stratum','verified'],[(c,'ETF',i+1,'local',0) for i,c in enumerate(codes)])
    x=[(.012*math.sin(i),.015*math.cos(i/3),.001*math.cos(i/7)) for i in range(len(cal))]
    save(folder/'f_pool.csv',['key','group'],[('a','eq'),('b','eq'),('c','fi')])
    save(folder/'f.csv',['date','a','b','c'],[(d,*z) for d,z in zip(cal,x)])
    rows=[]
    for j,c in enumerate(codes):
        nav=1
        for i,d in enumerate(cal):
            r=.5*x[i][0]+.3*x[i][1]+.2*x[i][2]+(j+1)*.00003*math.sin(i/5)
            nav*=1+r
            if j==7 and 412<=i<=420:continue
            rows.append([c,d,repr(nav),r*100,'split' if j==0 and i==409 else 'none'])
    schema=['code','date','nav','return_pct','event']
    save(folder/'nav.csv',schema,rows)
    start=cal[175].strftime('%Y%m%d')
    first=cal[400].strftime('%Y%m%d')
    end=cal[-6].strftime('%Y%m%d')
    for path,mode in [('a','daily'),('b','weekly')]:
        run(build/'forecast09',folder,'f',path,0,1,start,end,1,12,mode)
    a=list(read(folder/'a/estimates.csv'))
    b=list(read(folder/'b/estimates.csv'))
    assert len(a)==len(b)==(len(cal)-5-175)*len(codes)
    assert all(x['cls']==y['cls'] and x['version']==y['version'] for x,y in zip(a,b))
    assert any(x['q']!=y['q'] for x,y in zip(a,b))
    assert any(x['reason']=='anchor_too_old' for x in a)
    assert any(x['net']=='ok' for x in a)
    assert any(x['net']=='median_limit' for x in a)
    assert all(float(x['bootstrap'])>=0 for x in a if x['reason']=='ok')
    # Independently replay the delayed calibration for one fund, including abstentions.
    observed={d.strftime('%Y%m%d'):(nav,flag) for c,d,nav,r,flag in rows if c==codes[0]}
    h,r_hist=[],[]
    for row in (x for x in a if x['code']==codes[0]):
        assert int(row['q_n'])==len(h[-126:])
        check(row['q'],quant([abs(v) for v,w in h[-126:]],90))
        check(row['qh'],quant([w for v,w in h[-126:]],90))
        check(row['log_low'],quant([v for v,w in h[-126:]],5))
        check(row['median'],quant(r_hist[-126:],50))
        if row['r']!='nan':r_hist.append(float(row['r']))
        nav,flag=observed[row['date']]
        if flag=='none' and row['cls']!='nan':
            h.append((1e4*math.log(float(nav)/float(row['cls'])),1e4*abs(math.log(float(row['anchor'])/float(nav)))))
    quotes=[]
    for r in a:
        if not first<=r['date']<=end:continue
        j=codes.index(r['code'])
        price=r['cls'] if j==1 else '1.1'
        quotes.append([r['code'],r['date'],'missing' if j==2 else 'positive_volume','' if j==2 else price])
    save(folder/'quotes.csv','code date status price'.split(),quotes)
    args=('scope.csv','quotes.csv','g',first,end,'a/estimates.csv')
    run(build/'choose09',folder,*args)
    run(build/'choose09',folder,*args,fail=True)
    save(folder/'duplicate.csv','code date status price'.split(),[*quotes,quotes[0]])
    run(build/'choose09',folder,'scope.csv','duplicate.csv','bad',first,end,'a/estimates.csv',fail=True)
    save(folder/'leak.csv','code date status price event'.split(),([*r,'none'] for r in quotes))
    run(build/'choose09',folder,'scope.csv','leak.csv','bad',first,end,'a/estimates.csv',fail=True)
    decisions=list(read(folder/'g/choices.csv'))
    assert all(x['sign']=='0' and x['answer']=='0' for x in decisions if x['code']==codes[1])
    assert all(x['status']=='quote_missing' and x['navready']=='1' for x in decisions if x['code']==codes[2])
    for d in set(r['date'] for r in decisions):
        sec=[x for x in read(folder/'g/ranks.csv') if x['date']==d and x['scope']=='all']
        assert sum(int(x['base']) for x in sec)==sum(int(x['bound']) for x in sec)==int(sec[0]['n'])*8//10
    save(folder/'events.csv',['code','date'],[(codes[3],first)])
    save(folder/'calendar.csv',['idx','date'],enumerate(d.strftime('%Y%m%d') for d in cal))
    run(build/'settle09',folder,'nav.csv','quotes.csv','t','g','events.csv','calendar.csv',1,'a/estimates.csv')
    truth=list(read(folder/'t/truth.csv'))
    assert any(x['flag']=='unit' and x['loss']=='-1' for x in truth)
    assert all(x['loss']=='1' for x in truth if x['code']==codes[1])
    seq=list(read(folder/'t/clock_primary.csv'))
    assert sum(x['settled']=='0' for x in seq)==5
    assert all(x['out_count']==x['in_count'] for x in seq)
    # A same-day label corruption cannot change its own estimate or the past.
    changed=[]
    for c,d,v,r,event in rows:
        if c==codes[0] and d==cal[415]:v='1.3';r=3
        changed.append([c,d,v,r,event])
    save(folder/'mutated.csv',schema,changed)
    (folder/'nav.csv').rename(folder/'original.csv')
    (folder/'mutated.csv').rename(folder/'nav.csv')
    run(build/'forecast09',folder,'f','changed',0,1,start,end,1,12,'daily')
    mutated=list(read(folder/'changed/estimates.csv'))
    assert all(x==y for x,y in zip(a,mutated) if x['date']<=cal[415].strftime('%Y%m%d') or x['code']!=codes[0])
    assert any(x!=y for x,y in zip(a,mutated))
    print('release, weekly/daily, delayed corrections, one-day gap, horizon, purity, coverage, event post-audit, no leakage: OK')


if __name__=='__main__':
    target=Path(sys.argv[1]).resolve()
    build=Path(sys.argv[2]).resolve()
    fixture(target/'fixture', build/'check08')
    panel(target/'panel',build)
