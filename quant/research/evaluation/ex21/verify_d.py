"""Read only the authorized D projection plus the appropriate blind side of the study.
Separate entry points keep prices out of NAV-only target evaluation.
"""
from decimal import Decimal
import math
from pathlib import Path
import sys

import numpy as np
import pandas as pd

from prepare_a import require
from verify_c import frame, KEY, KNOTS


def outcomes(base,labels):
    targets=pd.read_csv(
        labels/"targets.csv",dtype={"code":"string","nav":"string"})
    flags=frame(labels/"events.csv")
    require(not flags.duplicated(KEY).any() and not targets.duplicated(KEY).any(),"ambiguous labels")
    u=base.merge(targets,on=KEY,validate="one_to_one",how="left",sort=False)
    require(len(targets)==len(u)==len(base) and u.status.notna().all(),"label calendar")
    dates={c:np.sort(x.date.to_numpy()) for c,x in flags.groupby("code",sort=False)}
    active=np.zeros(len(u),bool)
    for c,indices in u.groupby("code",sort=False).indices.items():
        if c not in dates:continue
        v=u.iloc[indices];d=dates[c]
        a=np.where(v.base_date>0,v.base_date,v.date-1)
        active[indices]=np.searchsorted(d,v.date,side="right")>np.searchsorted(d,a,side="right")
    result=u.status.to_numpy().copy()
    ok=result=="ok"
    result[ok&(u.base_date.to_numpy()==0)]="no_anchor"
    result[ok&active]="unit"
    return u,result


def direction(c,labels,output):
    names="date code base_date eligibility sign price".split()
    x=pd.read_csv(c/"choices.csv",dtype={"code":"string","price":"string"},usecols=names)
    u,checks=outcomes(x,labels)
    z=frame(output/"truth.csv")
    require(u[KEY].equals(z[KEY]) and np.array_equal(checks,z.label),"unit check")
    verified=u.eligibility.eq("eligible")&(checks=="ok")
    require(np.array_equal(verified,z.verified) and np.array_equal(verified,z.loss.notna()),"label denominator")
    def sign(p,y):
        p,y=Decimal(p),Decimal(y)
        return int(p>y)-int(p<y)
    q=u.loc[verified]
    actual=np.fromiter((sign(p,y) for p,y in zip(q.price,q.nav)),dtype=int)
    require(np.array_equal(actual,z.loc[verified,"true_sign"]),"direction decimal equality")
    require(np.array_equal(actual!=q.sign.to_numpy(),z.loc[verified,"loss"]),"classification")
    print("Decimal direction and unit checks",len(x))


def nav(a,b,labels,output):
    base=frame(a/"rows.csv")
    u,checks=outcomes(base,labels)
    z=frame(output/"brier.csv")
    require(u[KEY].equals(z[KEY]) and np.array_equal(checks,z.label),"no-price labels")
    valid=z.status.eq("ok")&(z.label=="ok")
    require(np.array_equal(valid,z.observed),"Brier denominator")
    require(z.loc[~valid,["forest","global","empirical"]].isna().all().all(),"Brier imputation")
    prior=np.loadtxt(b/"mean.csv",delimiter=",")
    outcomes36=np.zeros((len(u),36),dtype=bool)
    gold=u.loc[valid]
    q=np.maximum(1.,gold.q.to_numpy())
    normalized=np.fromiter((10000.*math.log(float(t)/p) for t,p in zip(gold.nav,gold.cls)),dtype=float)/q
    outcomes36[valid]=np.column_stack((normalized[:,None]>=KNOTS,-normalized[:,None]>=KNOTS))
    totals=np.zeros((3,36))
    def check(col,loss,indices,which):
        np.testing.assert_allclose(loss.mean(axis=1),z.loc[indices,col],rtol=0.,atol=2e-14)
        totals[which]+=loss.sum(axis=0)
    start=0
    for pred in frame(b/"forest.csv",chunksize=8192):
        chunk=u.iloc[start:start+len(pred)]
        require(chunk[KEY].equals(pred[KEY]) and pred.status.equals(z.loc[pred.index,"status"]),"prediction join")
        indices=pred.index[valid.iloc[pred.index]]
        start+=len(pred)
        p=pred.loc[indices,["p"+str(j) for j in range(36)]].to_numpy(float)
        expected=outcomes36[indices]
        check("forest",(p-expected)**2,indices,0)
        check("global",(prior-expected)**2,indices,1)
    require(start==len(u),"missing Brier output")
    buf=frame(a/"history.csv")
    ledgers={c:y for c,y in buf.groupby("code",sort=False)}
    for c,idx in u.groupby("code",sort=False).indices.items():
        j=idx[valid.iloc[idx].to_numpy()]
        if not len(j):continue
        signals=u.iloc[j]
        history=ledgers[c]
        stop=np.searchsorted(history.visible,signals.date.to_numpy()*1000000+150500,side="right")
        window=stop[:,None]-1-np.arange(126)
        available=window>=0
        counts=available.sum(axis=1)
        require(np.array_equal(counts,signals.q_n),"tape length for Brier")
        v=history.residual.to_numpy()[np.maximum(window,0)]/np.maximum(1.,signals.q.to_numpy())[:,None]
        estimates=np.column_stack([((available&(s*v>=cut)).sum(axis=1)/counts)
                                   for s in (1,-1) for cut in KNOTS])
        check("empirical",(estimates-outcomes36[j])**2,j,2)
    target=frame(output/"brier_targets.csv")
    require(np.all(target.n==valid.sum()) and len(target)==36,"Brier by threshold")
    if valid.any():
        np.testing.assert_allclose(totals.T/valid.sum(),target[["forest","global","empirical"]],rtol=0.,atol=4e-12)
    print("Independent price-free Brier and distribution grid checks",len(u))


if __name__=="__main__":
    scope=sys.argv[1]
    require(scope in ("D-dir","D-nav"),"verification entry")
    (direction if scope=="D-dir" else nav)(*map(Path,sys.argv[2:]))
