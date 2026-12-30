"""Independent evaluation after predictions have been sealed. No training reads this table."""
import numpy as np
import pandas as pd
from pathlib import Path
import sys

def bounds(h,g):
    h,g=np.asarray(h,float),np.asarray(g,float)
    if h.ndim!=1 or h.shape!=g.shape or not len(h):
        raise ValueError('support')
    if not (np.isfinite(h).all() and np.isfinite(g).all() and
            h.min()>=0 and g.min()>=0 and max(h.sum(),g.sum())<=1+1e-12):
        raise ValueError('mass')
    h=h/max(1,h.sum())
    g=g/max(1,g.sum())
    a,b=h.sum(),g.sum()
    # OTHER is an admissible extra category. It has no known lower mass.
    H=np.r_[h,0]+(1-a)*np.eye(len(h)+1)
    G=np.r_[g,0]+(1-b)*np.eye(len(h)+1)
    upper=max(abs(G-row).sum(axis=1).max()/2 for row in H)
    lower=max(0.,np.maximum(h,g).sum()-1)
    assert lower<=upper+1e-12
    common=(h>0)&(g>0)
    x,y=h[common],g[common]
    tv=cosine=None
    if len(x):
        tv=abs(x/x.sum()-y/y.sum()).sum()/2
        cosine=x@y/(np.linalg.norm(x)*np.linalg.norm(y))
    return dict(h_known=a,g_known=b,h_unknown=1-a,g_unknown=1-b,
                shared=len(x),h_shared=x.sum(),g_shared=y.sum(),
                conditional_tv=tv,conditional_cosine=cosine,
                tv_lower=lower,tv_upper=upper)

def run(source,dest):
    records=pd.read_csv(source,dtype=str,keep_default_na=False)
    rows=[]
    for (date,c),r in records.groupby(['quarter','code']):
        reason=[]
        if r.dictionary.nunique()!=1 or not r.dictionary.iloc[0]:reason.append('dictionary')
        for flag in ['same_period','long_only','verified','released']:
            if not r[flag].eq('1').all():reason.append(flag)
        if r.industry.duplicated().any() or r.industry.isin(['','OTHER','UNKNOWN']).any():reason.append('support')
        result={}
        if not reason:
            try:result=bounds(r.h.values,r.g.values)
            except ValueError as e:reason.append('mass')
            if result and min(result['h_known'],result['g_known'])<=0:reason.append('no_coverage')
        rows.append(dict(quarter=date,code=c,status=','.join(reason) or 'proxy',**result))
    pd.DataFrame(rows).to_csv(dest,index=False)

def test():
    from scipy.optimize import linprog
    from scipy.spatial.distance import cdist
    rng=np.random.default_rng(20261230)
    for n in range(1,9):
        for j in range(20):
            a,b=rng.dirichlet(np.ones(n+1),size=2)
            h,g=a[:-1],b[:-1]
            r=bounds(h,g)
            # LP maximizes common submass by minimizing absolute distance.
            k=n+1
            A=np.c_[np.eye(k),-np.eye(k)]
            I=np.eye(k)
            lp=linprog(np.r_[np.zeros(2*k),np.full(k,.5)],
                       A_ub=np.vstack([np.c_[A,-I],np.c_[-A,-I]]),b_ub=np.zeros(2*k),
                       A_eq=np.kron(np.eye(2,3),np.ones(k)),b_eq=np.ones(2),
                       bounds=[(v,None) for v in np.r_[h,0,g,0,np.zeros(k)]])
            assert lp.success and abs(lp.fun-r['tv_lower'])<1e-9
            x=np.r_[h,0]+a[-1]*rng.dirichlet(np.ones(k),size=20)
            y=np.r_[g,0]+b[-1]*rng.dirichlet(np.ones(k),size=20)
            distances=cdist(x,y,'cityblock')/2
            assert distances.min()>=r['tv_lower']-1e-12 and distances.max()<=r['tv_upper']+1e-12
    assert bounds([1,0],[0,1])['tv_lower']==1
    assert bounds([0],[0])['tv_upper']==1
    assert bounds([.3],[.1])['shared']==1
    assert bounds([.5,.5],[.5,.5])['tv_upper']==0
    for invalid in [[1.1],[-.1],[np.nan],[np.inf]]:
        try:bounds(invalid,[1])
        except ValueError:continue
        raise AssertionError()
    print('160 HiGHS LP checks, 64000 random completion pairs and boundary checks passed')

if __name__=='__main__':
    if sys.argv[1:]==['test']:test()
    else:run(*sys.argv[1:])
