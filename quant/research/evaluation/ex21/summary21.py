"""Offline inference for the locked date calendar. Only C and D tables are accepted."""
import json
from pathlib import Path
import sys

import numpy as np
import pandas as pd

from inference21 import PRINCIPAL, ORDER, FREE, BINS, answer, daily, div, sampling
from prepare_a import require, sha
from verify_c import cohort, frame, ranks_only, KEY


def save_csv(path,data):
    data.to_csv(path,index=False,mode="x",encoding="utf8",lineterminator="\n",float_format="%.17g")


def save_json(path,obj):
    with path.open('x',encoding='utf8',newline='\n') as f:
        json.dump(obj,f,sort_keys=True,indent=2,allow_nan=False);f.write("\n")


def states(df,selected):
    m=df.eligible.to_numpy()
    is_known=df.verified.to_numpy()==1
    known=selected&is_known
    errors=known&(df.loss.to_numpy()==1)
    require((~selected|m).all(),"unavailable answer")
    return pd.DataFrame(dict(roster=np.ones(len(df),np.int8),technical=~m,eligible=m,
        answered=selected,abstain=m&~selected,verified=known,wrong=errors,correct=known&~errors,
        unknown=selected&~is_known,at_par=df.eligibility.eq("at_par").to_numpy(),
        excluded_small=m&(df.n.to_numpy()<5)),copy=False)


def rates(g):
    s=g.copy()
    upper=g.wrong+g.unknown
    s["coverage_roster"]=div(g.answered,g.roster)
    s["coverage_eligible"]=div(g.answered,g.eligible)
    s["observed_accuracy"]=div(g.correct,g.verified)
    s["observed_risk"]=div(g.wrong,g.verified)
    s["risk_low"]=div(g.wrong,g.answered)
    s["risk_high"]=div(upper,g.answered)
    for factor,base in (("roster",g.roster),("eligible",g.eligible)):
        s["unknown_per100_"+factor]=100*div(g.unknown,base)
        s["error_per100_"+factor+"_low"]=100*div(g.wrong,base)
        s["error_per100_"+factor+"_high"]=100*div(upper,base)
    s["loss_low"]=div(g.wrong+.05*g.abstain,g.eligible)
    s["loss_high"]=div(upper+.05*g.abstain,g.eligible)
    return s


def groups(d):
    # Fixed, descriptive size bands; never used for ranking. Keep exact ranks in funds.csv.
    return {"date":d.date,"fund":d.code,"board":d.board,"year":d.date//10000,
        "direction":d.sign,"anchor_lag":d.lag,"rank_bin_start":(d.size_rank-1)//50*50+1}


def describe(d,name,out):
    metrics=[];splits=[];funds=[];days=[]
    members=d[["code","board","size_rank","u"]].drop_duplicates()
    require(not members.code.duplicated().any(),"unstable fund identity")
    dimensions=groups(d)
    for tier,policies in (("free",FREE),("k",ORDER),("k20",ORDER)):
        for policy in policies:
            selected=answer(d,tier,policy)
            x=states(d,selected)
            stats=rates(x.sum().to_frame().T)
            by_day=by_fund=None
            for key,values in dimensions.items():
                z=rates(x.groupby(values,sort=True,dropna=False).sum())
                if tier!="free":z[["loss_low","loss_high"]]=np.nan
                z.insert(0,"policy",policy)
                z.insert(0,"tier",tier)
                if key=="date":
                    by_day=z
                    days.append(z.reset_index(names="date"))
                elif key=="fund":
                    by_fund=z
                    funds.append(z.reset_index(names="code").merge(members,on="code",validate="one_to_one"))
                else:
                    z.insert(0,"dimension",key)
                    splits.append(z.reset_index(names="level"))
            if tier!="free":stats[["loss_low","loss_high"]]=np.nan
            entry=dict(tier=tier,policy=policy,**stats.iloc[0].to_dict())
            entry.update(days=len(by_day),funds=len(by_fund),
                days_technical_empty=int((by_day.eligible==0).sum()),
                days_eligible_zero_answers=int(((by_day.eligible>0)&(by_day.answered==0)).sum()),
                days_all_boards_too_small=int(((by_day.eligible>0)&(by_day.eligible==by_day.excluded_small)).sum()),
                days_no_answer=int((by_day.answered==0).sum()),days_no_verified=int((by_day.verified==0).sum()),
                funds_no_eligible=int((by_fund.eligible==0).sum()),
                funds_no_answer=int((by_fund.answered==0).sum()),funds_no_verified=int((by_fund.verified==0).sum()),
                top10_share=by_fund.answered.nlargest(10).sum()/selected.sum() if selected.any() else np.nan)
            for label,block in [("daily",by_day),("macro",by_fund)]:
                for key in ["observed_accuracy","observed_risk","risk_low","risk_high",
                             "coverage_roster","coverage_eligible","loss_low","loss_high"]:
                    entry[label+"_"+key]=block[key].mean()
            metrics.append(entry)
    save_csv(out/(name+"_policies.csv"),pd.DataFrame(metrics))
    for key,tables in (("by_fund",funds),("by_day",days),("groups",splits)):
        save_csv(out/(name+"_"+key+".csv"),pd.concat(tables,ignore_index=True))
    # Reason diagnosis remains separable when both NAV and quote are absent.
    cols=["board","source","forest","quote","eligibility","label"]
    save_csv(out/(name+"_gaps.csv"),d.groupby(cols,dropna=False).size().reset_index(name="count"))
    rows=[]
    for j,(lo,hi) in enumerate(zip(BINS[:-1],BINS[1:])):
        mask=d.eligible & d.w.ge(lo) & (d.w.le(hi) if hi==1 else d.w.lt(hi))
        z=rates(states(d,mask.to_numpy()).sum().to_frame().T)
        rows.append(dict(bin=j,lower=lo,upper=hi,last=int(hi==1),**z.iloc[0].to_dict()))
    require(sum(row["answered"] for row in rows)==d.eligible.sum(),"unbinned score")
    save_csv(out/(name+"_bins.csv"),pd.DataFrame(rows))


def compare(d,name,tier,out):
    z=daily(d,tier)
    save_csv(out/(name+"_"+tier+"_daily.csv"),z)
    rows=[]
    base_w=answer(d,tier,"w")
    for baseline in ORDER:
        if baseline=="w":continue
        c=baseline+"_"
        rows.append(dict(scope=name,tier=tier,baseline=baseline,days=len(z),selected=z.k.sum(),
            nonzero=(z.k>0).sum(),observed=z[c+"observed"].notna().sum(),no_eligible=(z.eligible==0).sum(),
            no_large_panel=((z.eligible>0)&(z.sufficient==0)).sum(),
            zero_trigger=((z.sufficient>0)&(z.k==0)).sum(),
            shared=z[c+"both"].sum(),shared_unknown=z[c+"both_unknown"].sum(),
            exchanged=z[c+"exchanged"].sum(),baseline_only_errors=z[c+"out_error"].sum(),
            w_only_errors=z[c+"in_error"].sum(),baseline_only_missing=z[c+"out_unknown"].sum(),
            w_only_missing=z[c+"in_unknown"].sum(),difference=z[c+"observed"].mean(),
            baseline_paired_daily_risk=z.loc[z[c+"observed"].notna(),"rate_"+baseline].mean(),
            w_paired_daily_risk=z.loc[z[c+"observed"].notna(),"rate_w"].mean(),
            sharp_low=z[c+"lower"].mean(),sharp_high=z[c+"upper"].mean()))
        # Keep identities in a local-only audit table without disclosing the source price or raw NAV.
        if baseline not in PRINCIPAL:continue
        b=answer(d,tier,baseline)
        changed=b^base_w
        table=d.loc[changed,KEY+["board","label","verified","loss"]].copy()
        table["baseline_only"]=b[changed].astype(int)
        save_csv(out/(name+"_"+tier+"_"+baseline+"_swaps.csv"),table)
    return z,rows


def run(c,nav,truth,out,expected):
    require(not out.exists(),"new statistics directory")
    choices=frame(c/"choices.csv",usecols=lambda k:k!="price")
    ranked=frame(c/"ranks.csv")
    labels=frame(truth/"truth.csv")
    brier=frame(nav/"brier.csv")
    require(choices[KEY].equals(labels[KEY]) and choices[KEY].equals(brier[KEY]),"settlement order")
    require(choices.date.nunique()==expected and len(choices)==expected*choices.code.nunique(),"full calendar required")
    require((brier.label==labels.label).all() and (brier.status==choices.forest).all(),"outcome disagreement")
    require(np.array_equal(labels.verified,labels.label.eq("ok")&choices.eligibility.eq("eligible")),"label mask")
    require(np.array_equal(brier.observed,brier.status.eq("ok")&brier.label.eq("ok")),"Brier mask")
    for term in ["forest","global","empirical"]:
        require(np.array_equal(brier[term].notna(),brier.observed==1) and
                brier.loc[brier.observed==1,term].between(0.,1.).all(),"Brier domain")
    eligible=labels.verified.eq(1)
    require(choices.loc[eligible,"sign"].ne(labels.loc[eligible,"true_sign"]).eq(labels.loc[eligible,"loss"]).all(),"loss direction")
    require(labels.loc[~eligible,"loss"].isna().all(),"imputed loss")
    data=choices.merge(labels,on=KEY,validate="one_to_one")
    brier["u"]=data.u
    out.mkdir()
    pairs=[];forecasts=[]
    for scope in ("U","R"):
        d=cohort(data,ranked,scope)
        ranks_only(d)
        for tier in ("k","k20"):
            by_day,records=compare(d,scope,tier,out)
            pairs.extend(records)
            if scope=="U" and tier=="k":
                stats,conclusion=sampling(by_day,out)
                save_csv(out/"primary_intervals.csv",stats)
                save_json(out/"primary.json",conclusion)
        describe(d,scope,out)
        if scope=="R":
            # Do not rerank within the previously seen subgroup or its individual strata.
            overlap=d.loc[d.u==0].reset_index(drop=True)
            if len(overlap):describe(overlap,"seen_in_R",out)
    for name,v in [("R",brier),("U",brier[brier.u==1]),("seen_in_R",brier[brier.u==0])]:
        if v.empty:continue
        for stratum,sample in [("all",v),*list(v.groupby(v.date//10000)),*list(v.groupby("board"))]:
            valid=sample["observed"].eq(1)
            for term in ["forest","global","empirical"]:
                forecasts.append(dict(scope=name,stratum=stratum,comparator=term,roster=len(sample),
                    projected=sample.status.eq("ok").sum(),n=valid.sum(),mean=sample[term].mean(),
                    daily_mean=sample.groupby('date')[term].mean().mean()))
    save_csv(out/"brier_summary.csv",pd.DataFrame(forecasts))
    save_csv(out/"contrasts.csv",pd.DataFrame(pairs))
    receipt="".join(sha(f)+"  "+f.name+"\n" for f in sorted(out.glob("*")))
    (out/"report.sha").write_bytes(receipt.encode("ascii"))
    print("report checksum",sha(out/"report.sha"))


if __name__=="__main__":
    run(*map(Path,sys.argv[1:5]),int(sys.argv[5]))
