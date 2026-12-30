"""Independent replication of the date-paired endpoint, run inside one evidence directory."""
import json, hashlib
from pathlib import Path
import pandas as pd
import numpy as np
from scipy.stats import norm

def inference(x):
    x=np.asarray(x,float)
    n=len(x)
    if n==0:return {'n':0}
    ans=dict(n=n,effect=float(x.mean()))
    if n<2:return ans
    z=x-x.mean()
    var=z@z+2*sum((1-j/20)*(z[j:]@z[:-j]) for j in range(1,min(n,20)))
    se=np.sqrt(max(0,var))/n
    ans.update(hac=float(se),mde80=float(2.802*se))
    if se>0:ans['p']=float(2*norm.sf(abs(x.mean()/se)))
    for b in (20,5,10,40):
        if n<2*b:continue
        rng=np.random.default_rng(20261230)
        sims=[]
        for i in range(0,4999,100):
            starts=rng.integers(0,n-b+1,(min(100,4999-i),(n+b-1)//b))
            sims.extend(x[(starts[:,:,None]+np.arange(b)).reshape(len(starts),-1)[:,:n]].mean(1))
        ans[str(b)]=np.quantile(sims,[.025,.975]).tolist()
    return ans

def run():
    a=pd.read_csv('audit.tsv',sep=' ',dtype={'code':str,'date':str})
    assert a['mode'].nunique()==1 and not a.duplicated(['code','date']).any()
    a.groupby(['type','status']).size().to_csv('funnel.csv')
    a['lagbin']=np.where(a.lag==1,'1','other')
    m=a.eligible.eq(1)&a.label.gt(0)
    x=a.loc[m & a.cls.gt(0)&a.stable.gt(0)].copy()
    x['gain']=10000*(np.log(x.cls/x.label).abs()-np.log(x.stable/x.label).abs())
    daily=x.groupby('date').gain.agg(['mean','size'])
    daily.to_csv('daily.csv')
    summary={'mode':a['mode'].iat[0],'input':len(a),'paired':len(x),'primary':inference(daily['mean']),
             'weekly':inference(daily.groupby(pd.to_datetime(daily.index).to_period('W')).mean()['mean']),
             'drop_year':{y:inference(daily.loc[~daily.index.str.startswith(y),'mean']) for y in set(daily.index.str[:4])}}
    methods=['anchor','cls','stable','single','equal','ewls','lasso']
    if Path('hold.txt').exists():
        h=pd.read_csv('hold.txt',sep=' ',names=['date','code','ann','recv','w','ret'],dtype=str)
        for k in ['w','ret']:h[k]=pd.to_numeric(h[k])
        assert h.w.between(0,1).all()
        h['ok']=(h.ann<=h.recv)&(h.recv<=h.date+'150500')&h.ret.notna()
        h['r']=h.w*h.ret
        g=h.groupby(['date','code']).agg(n=('ok','size'),ok=('ok','all'),coverage=('w','sum'),r=('r','sum'))
        g=g[g.ok & g.n.eq(10) & g.coverage.between(1e-12,1)]
        a=a.join(g,on=['date','code'])
        a['top10']=a.anchor*(1+a.r)
        a['scaled']=a.anchor*(1+a.r/a.coverage)
        methods+=['top10','scaled']
    results=[];pvals={}
    for method in methods:
        valid=m&a[method].gt(0)
        for sample,mask in [('available',valid),('common',valid&a.cls.gt(0)&a.stable.gt(0)),('fallback',m&a.anchor.gt(0))]:
            y=a.loc[mask].copy()
            y['estimate']=y[method].where(y[method]>0,y.anchor)
            y['error']=1e4*np.log(y.estimate/y.label)
            if sample=='common' and method not in ('cls','stable'):
                diff=1e4*np.log(y.cls/y.label).abs()-y.error.abs()
                pvals[method]=inference(diff.groupby(y.date).mean())
            for level,sub in [('all',y),*y.groupby('type'),*y.groupby('lagbin')]:
                if sub.empty:continue
                e=sub.error
                price=sub[sub.price>0]
                results.append([method,sample,level,len(e),int(sub[method].isna().sum()),e.abs().mean(),e.abs().median(),np.sqrt((e**2).mean()),e.abs().quantile(.95),
                    (np.sign(sub.estimate-sub.anchor)==np.sign(sub.label-sub.anchor)).mean(),len(price),
                    (np.sign(price.price-price.estimate)==np.sign(price.price-price.label)).mean()])
    pd.DataFrame(results,columns='method sample level n fallback mae median rmse p95 movement n_price direction'.split()).to_csv('errors.csv',index=False)
    ordered=sorted(pvals,key=lambda k:pvals[k].get('p',1))
    prev=0
    for j,k in enumerate(ordered):
        prev=min(1,max(prev,(len(ordered)-j)*pvals[k].get('p',1)))
        pvals[k]['holm']=prev
    summary['secondary']=pvals
    y=a[m&a.lo.gt(0)&a.hi.ge(a.lo)]
    if len(y):
        score=y.hi-y.lo+20*((y.lo-y.label).clip(lower=0)+(y.label-y.hi).clip(lower=0))
        summary['interval']=[len(y),float(y.label.between(y.lo,y.hi).mean()),float(score.mean())]
    s=pd.read_csv('selection.tsv',sep=' ')
    for col in ['bound','strong','placebo']:
        z=s[s[col]>=0].copy()
        w=z.base-z[col]
        z['low']=w*z.error.clip(lower=0)+w.clip(upper=0)*(z.error<0)
        z['high']=w*z.error.clip(lower=0)+w.clip(lower=0)*(z.error<0)
        z['miss']=(z.error<0)&((z.base+z[col])>0)
        t=z.groupby('date')[['base','low','high','miss']].sum()
        if len(t):
            summary[col]=dict(lower=float((t.low/t.base).mean()),upper=float((t.high/t.base).mean()),complete=inference((t.low/t.base)[t.miss==0]))
    if Path('industry.txt').exists():
        f=pd.read_csv('industry.txt',sep=' ',names=['date','code','industry','model','holding'],dtype={'code':str})
        out=[]
        for key,g in f.groupby(['date','code']):
            g=g[g.industry!='UNKNOWN'].dropna()
            u,v=g.model.to_numpy(),g.holding.to_numpy()
            if u.sum()>0 and v.sum()>0:
                out.append([*key,u.sum(),v.sum(),u@v/np.linalg.norm(u)/np.linalg.norm(v),abs(u/u.sum()-v/v.sum()).sum()/2])
        pd.DataFrame(out,columns=['date','code','mapped_model','mapped_hold','cosine','tv_shared']).to_csv('industry.csv',index=False)
    summary['sha256']={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in [*Path('.').glob('*.txt'),Path('audit.tsv'),Path('selection.tsv'),Path(__file__)]}
    Path('report.json').write_text(json.dumps(summary,indent=2,sort_keys=True,allow_nan=False))

if __name__=='__main__':run()
