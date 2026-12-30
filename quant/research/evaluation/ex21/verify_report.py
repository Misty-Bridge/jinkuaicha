"""Independent reproduction of the primary test from frozen order statistics."""
import csv
import json
import math
from pathlib import Path
import sys

import numpy as np
import pandas as pd

from prepare_a import require

def read(p):
    return pd.read_csv(p,dtype={"code":"string"},float_precision="round_trip")

def archive(day,path):
    """A different bootstrap implementation, using multiplicities of date indices."""
    n=len(day)
    stats=read(path/"primary_intervals.csv")
    require(len(stats)==24,"statistics grid")
    supported=True
    interval_count=0
    n_draw=9999
    for block in (5,10,20,40):
        rng=np.random.default_rng(20261230)
        m=math.ceil(n/block)
        starts=rng.integers(0,n-block+1,size=(n_draw,m))
        require(np.array_equal(starts,np.loadtxt(path/("starts_"+str(block)+".csv"),delimiter=",",dtype=int,ndmin=2)),"different seed or blocks")
        complete=np.isfinite(day).astype(float)
        values=np.nan_to_num(day,nan=0.)
        # Accumulate the contribution of each whole contiguous block once,
        # replacing the last draw with the exact partial length of the calendar.
        def chunks(data):
            full=np.array([data[i:i+block].sum(axis=0) for i in range(n-block+1)])
            keep=n-(m-1)*block
            end=np.array([data[i:i+keep].sum(axis=0) for i in range(n-block+1)])
            return full[starts[:,:-1]].sum(axis=1)+end[starts[:,-1]]
        counts=chunks(complete);total=chunks(values)
        sample=np.divide(total,counts,out=np.full_like(total,np.nan),where=counts>0)
        for j,baseline in enumerate(("t","z")):
            for k,measurement in enumerate(("observed","lower","upper")):
                recorded=stats[(stats.block==block)&(stats.baseline==baseline)&(stats.measure==measurement)]
                require(len(recorded)==1,"nonunique interval")
                row=recorded.iloc[0]
                v=day[:,3*j+k]
                finite=v[np.isfinite(v)]
                col=sample[:,3*j+k]
                empty=int(np.isnan(col).sum())
                require(int(row.empty_draws)==empty and int(row.effective)==len(finite),"unsupported draw handling")
                require(row.status==("ok" if empty==0 else "no_effective_draw"),"interval status")
                if not empty:
                    low,high=np.percentile(col,[2.5,97.5],method="linear")
                    mu=float(finite.mean())
                    np.testing.assert_allclose([low,high,mu],[row.low,row.high,row["mean"]],atol=1e-13,rtol=0)
                    interval_count+=1
                if block==20 and measurement!="upper":
                    supported=bool(supported and empty==0 and low>0 and (measurement=="observed" or mu>0))
    signed=json.loads((path/"primary.json").read_text())
    require(signed["supported"]==supported and signed["both_required"],"test verdict")
    print("Second draw and interval implementation checked",interval_count,"of 24")


def verify(c,truth,path):
    ranks=read(c/"ranks.csv")
    u=ranks.loc[ranks.scope=="U",["date","code","k","rank_z","rank_t","rank_w"]]
    answers=read(truth/"truth.csv")
    joined=u.merge(answers,on=["date","code"],validate="one_to_one")
    require(len(joined)==len(u),"unmatched labels")
    k=joined.k.to_numpy()[:,None]
    rank=joined[["rank_t","rank_z","rank_w"]].to_numpy()
    selections=((rank>0)&(rank<=k)).astype(np.int64)
    losses=joined.loss.to_numpy()
    daily=[]
    for d,ix in sorted(joined.groupby("date",sort=False).indices.items()):
        y=losses[ix]
        X=selections[ix,:]
        length=X.sum(axis=0)
        require(length.max()==length.min(),"asymmetric quota")
        known=np.isfinite(y)
        n=X[known].sum(axis=0)
        full=length[0]
        errors=X[known].T@y[known]
        row=[d]
        for b in range(2):
            # The same unverified observation contributes a single signed coefficient.
            coef=X[:,b]-X[:,2]
            checked=coef[known]@y[known]
            low=checked+np.minimum(coef[~known],0).sum()
            high=checked+np.maximum(coef[~known],0).sum()
            row.extend([errors[b]/n[b]-errors[2]/n[2] if n.min()>0 else np.nan,
                        low/full if full else np.nan, high/full if full else np.nan])
        daily.append(row)
    actual=np.asarray(daily)
    saved=read(path/"U_k_daily.csv")
    columns=["date"]+[f"{k}_{v}" for k in ("t","z") for v in ("observed","lower","upper")]
    np.testing.assert_allclose(saved[columns].to_numpy(),actual,equal_nan=True,rtol=0.,atol=1e-15)
    archive(actual[:,1:],path)
    for cohort in ("U","R","seen_in_R"):
        if not (path/(cohort+"_policies.csv")).exists():continue
        total=read(path/(cohort+"_policies.csv")).set_index(["tier","policy"]).sort_index()
        count=["roster","eligible","answered","abstain","wrong","correct","unknown","verified","technical"]
        require((total.answered==total.correct+total.wrong+total.unknown).all() and
                (total.eligible==total.answered+total.abstain).all() and
                (total.roster==total.eligible+total.technical).all(),"partition")
        require(np.isnan(total.loc[("free","none"),"observed_accuracy"]),"policy with no answers")
        for suffix in ("by_day","by_fund"):
            sub=read(path/f"{cohort}_{suffix}.csv")
            summed=sub.groupby(["tier","policy"])[count].sum().sort_index()
            np.testing.assert_array_equal(summed[count].to_numpy(),total[count].to_numpy())
        groups=read(path/f"{cohort}_groups.csv")
        for _,part in groups.groupby("dimension"):
            summed=part.groupby(["tier","policy"])[count].sum().sort_index()
            np.testing.assert_array_equal(summed[count].to_numpy(),total[count].to_numpy())
    print("Shared missingness coefficients, full calendar, policies, exposure and strata reconcile")


if __name__=="__main__":verify(*map(Path,sys.argv[1:]))
