"""Independent consistency checks before a single outcome is attached."""
from pathlib import Path
import sys

import numpy as np
import pandas as pd

from prepare_a import require
from inference21 import ORDER

KEY=["date","code"]
KNOTS=np.array([0,.125,.25,.5,.75,1,1.25,1.5,2,2.5,3,4,6,8,12,16,32,64.])


def frame(p,**kwargs):
    return pd.read_csv(p,dtype={"code":"string"},float_precision="round_trip",**kwargs)


def cohort(choices,ranks,scope):
    u=choices if scope=="R" else choices.loc[choices.u==1]
    order=ranks.loc[ranks.scope==scope]
    d=u.merge(order,on=KEY,validate="one_to_one",sort=False).sort_values(KEY).reset_index(drop=True)
    require(len(d)==len(u)==len(order) and len(d)>0,"rank join")
    require(d.code.nunique()*d.date.nunique()==len(d),"incomplete panel")
    d["eligible"]=d.eligibility.eq("eligible")
    return d


def ranks_only(d):
    good=d.eligible
    require((d.loc[good].sign.abs()==1).all(),"flat candidate")
    by=[d.date,d.board]
    n=good.groupby(by,sort=False).transform("sum")
    k=(good&(d.z>2)).groupby(by,sort=False).transform("sum").where(n>=5,0)
    require(np.array_equal(n,d.n) and np.array_equal(k,d.k) and np.array_equal(n//5,d.k20),"board denominators")
    for key in ORDER:
        metric="prior_blend" if key=="prior" else key
        score=d[metric].where(good)
        require(np.array_equal(score.notna(),good) and np.all(np.isfinite(score[good])),"score coverage")
        rank=score.groupby(by,sort=False).rank(method="first",ascending=key not in ("z","s0")).fillna(0)
        require(np.array_equal(rank,d["rank_"+key]),"ordering or tie rule")
        if key in ("z","t","g","w"):
            require(np.array_equal(good&((score>2) if key=="z" else (score<=.05)),d["free_"+key]),"actual threshold")
    require(((d.s0[good]==d.m[good]-d.q[good])&
             (d.z[good]==d.m[good]/d.q[good].clip(lower=1.))&
             (d.w[good]==.5*(d.g[good]+d.t[good]))).all(),"score arithmetic")


def verify(a,b,c):
    choices=frame(c/'choices.csv')
    ranks=frame(c/'ranks.csv')
    require(set(ranks.scope)=={"R","U"},"population labels")
    for name in ("U","R"):
        u=cohort(choices,ranks,name)
        ranks_only(u)
    require(choices.sort_values(KEY).reset_index(drop=True)[KEY].equals(choices[KEY]),"feature order")
    signed=frame(a/'history.csv')
    all_days=frame(a/'rows.csv',usecols=KEY+["q_n","first","last","visible"])
    require(all_days[KEY].equals(choices[KEY]),"history join")
    bycode={c:x for c,x in signed.groupby("code",sort=False)}
    prior=np.loadtxt(b/'mean.csv',delimiter=",",ndmin=1)
    require(prior.shape==(36,),"prior size")
    j=choices.eligibility.eq("eligible").to_numpy()
    # Slice each fund independently. Later residuals remain in storage but cannot pass this date gate.
    for code,idx in all_days.groupby("code",sort=False).indices.items():
        sub=all_days.loc[idx]
        if code not in bycode:
            require(sub.q_n.eq(0).all() and not j[idx].any(),"missing residuals")
            continue
        buf=bycode[code]
        t=buf.visible.to_numpy();s=buf.decision.to_numpy();v=buf.residual.to_numpy()
        require((np.diff(t)>0).all() and (np.diff(s)>0).all(),"history order")
        stops=np.searchsorted(t,sub.date.to_numpy()*1000000+150500,side="right")
        left=np.maximum(stops-126,0);valid=stops>0
        require(np.array_equal(stops-left,sub.q_n),"history count")
        require(np.array_equal(s[left[valid]]*1000000+150500,sub["first"].to_numpy()[valid]),"start date")
        require(np.array_equal(s[stops[valid]-1]*1000000+150500,sub["last"].to_numpy()[valid]),"end date")
        require(np.array_equal(t[stops[valid]-1],sub.visible.to_numpy()[valid]),"end visibility")
        take=j[idx];points=idx[take]
        if not len(points):continue
        positions=stops[take,None]-1-np.arange(126)
        mask=positions>=left[take,None]
        historical=v[np.maximum(positions,0)]
        actual=choices.loc[points]
        matches=(actual.sign.to_numpy()[:,None]*historical >=actual.m.to_numpy()[:,None])&mask
        independent=(1+matches.sum(axis=1))/(2+mask.sum(axis=1))
        require(np.array_equal(independent,actual.t),"smoothed tail frequency")
    offset=0
    # Stream distributions to bound peak RSS. Piecewise linear interpolation is independent of C++.
    for p in frame(b/'forest.csv',chunksize=12000):
        comp=choices.iloc[offset:offset+len(p)];offset+=len(p)
        require(comp[KEY].equals(p[KEY]),"distribution order")
        eligible=comp.eligibility.eq("eligible")
        require((p.loc[eligible,"status"]=="ok").all(),"score on unavailable estimate")
        coeffs=p.loc[eligible,["p"+str(k) for k in range(36)]].to_numpy(float)
        z=comp.loc[eligible,"z"].to_numpy()
        sign=comp.loc[eligible,"sign"].to_numpy()
        pos=np.where(sign>0,0,18)
        lo=np.searchsorted(KNOTS,z,side="right")-1
        hi=np.minimum(lo+1,17)
        frac=np.divide(z-KNOTS[lo],KNOTS[hi]-KNOTS[lo],where=hi!=lo,out=np.zeros_like(z))
        a0=coeffs[np.arange(len(z)),pos+lo];a1=coeffs[np.arange(len(z)),pos+hi]
        g=a0+(a1-a0)*frac
        require(np.array_equal(g,comp.loc[eligible,"g"]),"conditional interpolation")
        mean=prior[pos+lo]+(prior[pos+hi]-prior[pos+lo])*frac
        require(np.array_equal(.5*(mean+comp.loc[eligible,"t"].to_numpy()),comp.loc[eligible,"prior_blend"]),"unconditional control")
    require(offset==len(choices),"distribution length")
    print("Independent projections, ranks, quotas and lagged tails matched",offset,len(ranks))


if __name__=="__main__":verify(*map(Path,sys.argv[1:]))
