"""Predeclared day-level contrasts on locked decisions. No model or score fitting."""
import hashlib
import math
from pathlib import Path

import numpy as np
import pandas as pd
from scipy.stats import binom

from prepare_a import require

SEED=20261230
REPS=9999
BLOCKS=(20,5,10,40)
PRINCIPAL=("t","z")
ORDER=("z","t","w","g","s0","prior")
FREE=("all","none","z","t","g","w")
BINS=(0.,.01,.025,.05,.1,.2,.35,.5,1.)


def answer(df,tier,rule):
    if tier=="free":
        if rule=="none":return np.zeros(len(df),dtype=bool)
        if rule=="all":return df.eligible.to_numpy()
        return df["free_"+rule].to_numpy()==1
    require(tier in ("k","k20") and rule in ORDER,"policy")
    ranks=df["rank_"+rule].to_numpy()
    return (ranks>0)&(ranks<=df[tier].to_numpy())


def div(a,b):
    a=np.asarray(a,dtype="float64")
    return np.divide(a,b,out=np.full_like(a,np.nan),where=np.asarray(b)>0)


def daily(df,tier):
    """Each row is one fund/day. Pool boards in counts before taking any ratios."""
    dates,position=np.unique(df.date.to_numpy(),return_inverse=True)
    n_dates=len(dates)
    def count(mask):
        return np.bincount(position[mask],minlength=n_dates)
    selected={name:answer(df,tier,name) for name in ORDER}
    known=df.verified.to_numpy()==1
    wrong=df.loss.to_numpy()==1
    eligible=df.eligible.to_numpy()
    marks=dict(date=dates,members=count(np.ones(len(df),dtype=bool)),eligible=count(eligible),
               sufficient=count(eligible&(df.n.to_numpy()>=5)),k=count(selected["w"]))
    require((~wrong|known).all() and (~known|eligible).all(),"verification")
    for name,mask in selected.items():
        require(np.array_equal(count(mask),marks["k"]),"unequal quotas")
        require((~mask|eligible).all(),"selected unavailable")
        checked=count(mask&known)
        errors=count(mask&wrong)
        marks["known_"+name]=checked
        marks["errors_"+name]=errors
        marks["missing_"+name]=marks["k"]-checked
        marks["rate_"+name]=div(errors,checked)
    common=np.logical_and.reduce([marks["known_"+x]>0 for x in ("t","z","w")])
    marks["three_known"]=common
    for name,mask in selected.items():
        if name=="w":continue
        prefix=name+"_"
        joint=mask&selected["w"]
        out=mask&~selected["w"]
        into=selected["w"]&~mask
        out_n=count(out)
        require(np.array_equal(out_n,count(into)),"swap imbalance")
        marks[prefix+"both"]=count(joint)
        marks[prefix+"both_unknown"]=count(joint&~known)
        marks[prefix+"exchanged"]=out_n
        marks[prefix+"out_error"]=count(out&wrong)
        marks[prefix+"in_error"]=count(into&wrong)
        marks[prefix+"out_unknown"]=count(out&~known)
        marks[prefix+"in_unknown"]=count(into&~known)
        contrast=marks[prefix+"out_error"]-marks[prefix+"in_error"]
        require(np.array_equal(contrast,marks["errors_"+name]-marks["errors_w"]),"shared loss mismatch")
        # Simultaneous rule comparison uses identical observed dates for both baselines.
        admissible=common if name in PRINCIPAL else (marks["known_"+name]>0)&(marks["known_w"]>0)
        marks[prefix+"observed"]=np.where(admissible,marks["rate_"+name]-marks["rate_w"],np.nan)
        marks[prefix+"lower"]=div(contrast-marks[prefix+"in_unknown"],marks["k"])
        marks[prefix+"upper"]=div(contrast+marks[prefix+"out_unknown"],marks["k"])
        require(np.all(np.abs(contrast-marks[prefix+"in_unknown"])<=out_n) and
                np.all(np.abs(contrast+marks[prefix+"out_unknown"])<=out_n),"infeasible sharp bounds")
    return pd.DataFrame(marks)


def dates_draws(n,block,reps=REPS):
    """Non-wrapping moving blocks. Generate one row per draw, reset for each length."""
    require(n>=block>0 and reps>0,"resampling grid")
    rng=np.random.default_rng(SEED)
    count=math.ceil(n/block)
    starts=np.empty((reps,count),dtype=np.int64)
    for j in range(reps):starts[j]=rng.integers(0,n-block+1,size=count)
    return starts


def repetitions(data,starts,block):
    """Return daily means on the exact sampled calendar, not a pool of decisions."""
    x=np.asarray(data,dtype=np.float64)
    require(x.ndim==2 and not np.isinf(x).any(),"nonfinite daily contrast")
    n,columns=x.shape
    require(starts.ndim==2 and starts.shape[1]==math.ceil(n/block) and
            starts.min()>=0 and starts.max()+block<=n,"invalid starts")
    out=np.empty((len(starts),columns),dtype=float)
    counts=np.empty_like(out,dtype=np.int32)
    # Work in batches to avoid retaining all sampled cross sections simultaneously.
    offset=np.arange(block)
    for a in range(0,len(starts),128):
        b=min(a+128,len(starts))
        ids=(starts[a:b,:,None]+offset).reshape(b-a,-1)[:,:n]
        drawn=x[ids]
        valid=np.isfinite(drawn)
        counts[a:b]=valid.sum(axis=1)
        out[a:b]=div(np.where(valid,drawn,0.).sum(axis=1),counts[a:b])
    return out,counts


def endpoint_noise(sample,p):
    """Marginal Monte Carlo quantile error, via conservative binomial order indices."""
    x=np.sort(sample)
    n=len(x)
    i=max(0,int(binom.ppf(.025,n,p))-1)
    j=min(n-1,int(binom.ppf(.975,n,p)))
    return float(x[i]),float(x[j])


def intervals(day,block,draws):
    columns=[x+"_"+k for x in PRINCIPAL for k in ("observed","lower","upper")]
    x=day[columns].to_numpy()
    means,counts=repetitions(x,draws,block)
    rows=[]
    for j,name in enumerate(columns):
        baseline,measure=name.split("_")
        item=x[:,j]
        valid=item[np.isfinite(item)]
        missing=int((counts[:,j]==0).sum())
        status="ok" if not missing and len(valid) else "no_effective_draw"
        data=dict(block=block,baseline=baseline,measure=measure,days=len(item),effective=len(valid),
            mean=float(valid.mean()) if len(valid) else None,draws=len(draws),empty_draws=missing,
            min_effective=int(counts[:,j].min()),max_effective=int(counts[:,j].max()),status=status)
        if status=="ok":
            v=means[:,j]
            data["low"],data["high"]=map(float,np.quantile(v,[.025,.975],method="linear"))
            data["low_mc_left"],data["low_mc_right"]=endpoint_noise(v,.025)
            data["high_mc_left"],data["high_mc_right"]=endpoint_noise(v,.975)
        rows.append(data)
    return rows


def decision(rows):
    """Intersection of two predeclared one-sided requirements. Never choose the better one."""
    index={(r["baseline"],r["measure"]):r for r in rows if r["block"]==20}
    result={}
    for name in PRINCIPAL:
        seen=index[name,"observed"];lo=index[name,"lower"]
        if seen["status"]!="ok" or lo["status"]!="ok":
            result[name]=None
        else:
            result[name]=bool(seen["low"]>0 and lo["mean"]>0 and lo["low"]>0)
    supported=all(x is True for x in result.values())
    return {"both_required":True,"tests":result,"supported":supported,
            "status":"incomplete" if None in result.values() else "computable"}


def sampling(day,dest):
    rows=[]
    hashes={}
    for block in BLOCKS:
        draws=dates_draws(len(day),block)
        file=dest/("starts_"+str(block)+".csv")
        with file.open("x",encoding="ascii",newline="") as f:np.savetxt(f,draws,fmt="%d",delimiter=",")
        hashes[str(block)]=hashlib.sha256(file.read_bytes()).hexdigest()
        rows.extend(intervals(day,block,draws))
    return pd.DataFrame(rows),dict(seed=SEED,repetitions=REPS,sha256=hashes,**decision(rows))
