"""Independent small-panel completion and draw checks, no fitted models."""
from itertools import product

import numpy as np
import pandas as pd

from inference21 import ORDER, BLOCKS, SEED, answer, daily, dates_draws, decision, intervals, repetitions


def fake(rng):
    rows=[]
    for t in range(46):
        for board,n in [("ETF",7),("LOF",5)]:
            k=int(rng.integers(0,n+1)) if t else 0
            ranks=np.stack([rng.permutation(n)+1 for _ in ORDER])
            for j in range(n):
                outcome=-1 if (j+3*t)%4==0 else int(rng.integers(0,2))
                rows.append(dict(date=t+1,code=board+str(j),board=board,eligible=True,n=n,k=k,k20=n//5,
                                 loss=np.nan if outcome<0 else outcome,verified=int(outcome>=0),
                                 **{"rank_"+rule:int(ranks[i,j]) for i,rule in enumerate(ORDER)}))
    return pd.DataFrame(rows)


def verify_bounds(df):
    checks=0
    for tier in ("k","k20"):
        table=daily(df,tier)
        for _,row in table.iterrows():
            group=df[df.date==row.date]
            sets={x:answer(group,tier,x) for x in ORDER}
            missing=group.loss.isna().to_numpy()
            k=sets["w"].sum()
            y=group.loss.to_numpy(copy=True)
            rates={name:y[mask&~missing].mean() if (mask&~missing).any() else np.nan
                   for name,mask in sets.items()}
            primary=all(np.isfinite(rates[a]) for a in ("z","w","t"))
            assert bool(row.three_known)==primary
            for name in ("z","t","s0","g","prior"):
                want=rates[name]-rates["w"] if (primary or name not in ("z","t")) else np.nan
                assert np.isclose(row[name+"_observed"],want,equal_nan=True)
                if not k:
                    assert np.isnan(row[name+"_lower"]) and np.isnan(row[name+"_upper"]);continue
                possible=[]
                for labels in product((0,1),repeat=int(missing.sum())):
                    y[missing]=labels
                    possible.append((y[sets[name]].sum()-y[sets["w"]].sum())/k)
                assert min(possible)==row[name+"_lower"] and max(possible)==row[name+"_upper"]
                assert row[name+"_both_unknown"]==(sets[name]&sets["w"]&missing).sum()
                checks+=1
    return checks


def verify_resampling(df):
    days=daily(df,"k")
    samples=0
    names=[k+"_"+t for k in ("t","z") for t in ("observed","lower","upper")]
    original=days[names].to_numpy()
    for size in BLOCKS:
        generator=np.random.default_rng(SEED)
        width=len(original)
        # Construct each sample by concatenating slices, including the incomplete last block.
        seeds=dates_draws(width,size,233)
        draws,counts=repetitions(original,seeds,size)
        for j in range(len(seeds)):
            starts=generator.integers(0,width-size+1,size=(width+size-1)//size)
            assert np.array_equal(starts,seeds[j])
            replica=np.concatenate([original[x:x+size] for x in starts])[:width]
            np.testing.assert_allclose(np.nanmean(replica,axis=0),draws[j],atol=1e-15,rtol=0)
            assert np.array_equal(counts[j],np.isfinite(replica).sum(axis=0))
            samples+=1
        summary=intervals(days,size,seeds)
        for z,row in enumerate(summary):
            lo,hi=np.percentile(draws[:,z],[2.5,97.5],method="linear")
            assert lo==row["low"] and hi==row["high"]
    empty=df.assign(k=0)
    none=intervals(daily(empty,"k"),20,dates_draws(width,20,61))
    assert not decision(none)["supported"] and all(x["empty_draws"]==61 for x in none)
    all_ok=[dict(block=20,baseline=k,measure=h,status="ok",mean=.01,low=.001)
            for k in ("z","t") for h in ("observed","lower")]
    assert decision(all_ok)["supported"]
    for row in all_ok:
        for field in (["low","mean"] if row["measure"]=="lower" else ["low"]):
            old=row[field];row[field]=0.
            assert not decision(all_ok)["supported"]
            row[field]=old
    return samples


def main():
    rng=np.random.default_rng(713)
    frame=fake(rng)
    print("enumerated date/policy bounds",verify_bounds(frame),"individual bootstrap replicas",verify_resampling(frame))
    # A common unknown must cancel if both rules choose exactly the same positions.
    for name in ORDER:frame["rank_"+name]=frame.rank_w
    matched=daily(frame,"k")
    assert matched.t_exchanged.sum()==0 and matched.t_both_unknown.sum()>0
    assert (matched.loc[matched.k>0,["t_lower","t_upper","z_lower","z_upper"]]==0.).all().all()
    print("shared outcomes, empty dates, paired denominator and intersection test: passed")


if __name__=="__main__":main()
