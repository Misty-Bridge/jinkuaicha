"""Independent check of the full public reports, using a token-by-token replay."""
import argparse
from collections import Counter,defaultdict
import csv
from fractions import Fraction
import hashlib
import math
from pathlib import Path

def require(ok,key):
    if not ok: raise ValueError(key)
def read(p):
    with p.open(encoding="ascii",newline="") as f:
        for row in csv.DictReader(f):
            require(None not in row.values() and None not in row,"width")
            yield row
def ratio(x,n):
    return Fraction(x,n) if n else None
def same(actual,expected,why):
    require(set(actual)==set(expected),("schema",set(actual)^set(expected)))
    for k,x in expected.items():
        y=actual[k]
        if x is None:valid=y=="NA"
        elif isinstance(x,(float,Fraction)):valid=math.isclose(float(y),float(x),rel_tol=2e-15,abs_tol=2e-15)
        else:valid=y==str(x)
        require(valid,(why,k))
def split(keys,final):
    return Counter(final[k] for k in keys)
def verify(source,out,method):
    dates=[x["date"] for x in read(source/"calendar.csv")]
    index={d:i for i,d in enumerate(dates)}
    members={x["code"]:x["board"] for x in read(source/"roster.csv")}
    sign={};daily=defaultdict(list);scores={}
    count=Counter();reason=Counter();by_fund=Counter();eligible_days=Counter()
    all_slots=set();proposed_fund=Counter()
    for x in read(source/"decisions.csv"):
        code=x["code"];t=index[x["date"]]
        k=t,code
        require(k not in all_slots and code in members,"input")
        all_slots.add(k)
        reason[x["eligible"],x["reason"]]+=1
        if x["eligible"]=="0":continue
        score=float(x["score"]);s=int(x["sign"])
        count[s]+=1;by_fund[code]+=1;eligible_days[t]+=1
        sign[k]=s
        if s and (score>2 if method=="z" else score<=.05):
            scores[k]=score
            daily[t].append(k)
            proposed_fund[code]+=1
    for d in daily:
        daily[d].sort(key=lambda k:((-1 if method=="z" else 1)*scores[k],k[1]))
    expected_slots=len(members)*len(dates)
    require(len(all_slots)==expected_slots,"calendar times roster")
    outcomes={(index[r["date"]],r["code"]):r["result"] for r in read(source/"labels.csv")}
    require(outcomes.keys()==scores.keys(),"final keys")
    require(reason=={(x["eligible"],x["reason"]):int(x["count"]) for x in read(out/"reasons.csv")},"reasons")
    tab={n:iter(read(out/(n+".csv"))) for n in ["summary","selection","funds","daily","profile","demand","checkpoints"]}
    group={}
    total=len(scores)
    eligible=sum(count.values())
    size=len(members)
    for delay in [5,1,0]:
        D=str(delay or "none")
        n_all=c_final=0
        demand=[]
        for j,day in enumerate(dates):
            n_all+=len(daily[j]);c_final+=split(daily[j],outcomes)["C"]
            already=sum(outcomes[k]=="C" for k in daily[j-delay]) if delay and j>=delay else 0
            before=(demand[-1]["C_before"] if demand else 0)+already
            post=c_final
            req=max(0,math.ceil(Fraction(19*n_all-20*before,19)))
            a=math.ceil(Fraction(19*n_all-20*post,19))
            b=math.ceil(Fraction(19*n_all-20*before,19))-a
            row=dict(delay=D,date=day,N_all=n_all,C_before=before,C_final=post,A=a,B=b,required=req)
            same(next(tab["demand"]),row,"demand")
            demand.append(row)
        star=max(demand,key=lambda t:t["required"])
        late=max(demand,key=lambda t:max(t["A"],0));lag=max(demand,key=lambda t:t["B"])
        r_star=star["required"];r_inf=max(late["A"],0)
        row=dict(delay=D,r_star=r_star,r_inf=r_inf,difference=r_star-r_inf,max_lag=lag["B"],
                 A_star=star["A"],B_star=star["B"])
        for tag,r in [("star",star),("inf",late),("lag",lag)]:
            row.update({"first_"+tag+"_date":r["date"],"N_"+tag:r["N_all"],
                        "C_before_"+tag:r["C_before"],"C_final_"+tag:r["C_final"]})
        same(next(tab["profile"]),row,"profile")
        for r in [20,0,1,5,100,None]:
            R=str(r) if r is not None else "all"
            c=m=0
            reserve=19*r if r is not None else None
            accepted=set();by_day=[];closed={}
            per_member=defaultdict(set)
            zero=longest=streak=blocked=all_blocked=any_day=0
            peak=-10**18;peak_date=None
            for j,date in enumerate(dates):
                due=by_day[j-delay] if delay and j>=delay else []
                update=split(due,outcomes)
                closed.update({k:outcomes[k] for k in due})
                c+=update["C"];m+=update["M"]
                if reserve is not None:reserve+=20*update["C"]
                n=len(accepted);pre=reserve
                today=[]
                for i,k in enumerate(daily[j],1):
                    take=reserve is None or reserve>=19
                    if take:
                        if reserve is not None:reserve-=19
                        accepted.add(k);today.append(k);per_member[k[1]].add(k)
                    final=outcomes[k] if take else "-"
                    known=(take and delay and j+delay<len(dates))
                    at=final if known else "P" if take else "-"
                    same(next(tab["selection"]),dict(delay=D,r=R,date=date,code=k[1],rank=i,sign=sign[k],
                         score=scores[k],taken=int(take),at_close=at,post_horizon=final),"selected")
                by_day.append(today)
                k=len(today);potential=len(daily[j]);after=len(accepted)
                streak=streak+1 if not k else 0
                longest=max(longest,streak);zero+=int(not k)
                blocked+=int(k<potential);all_blocked+=int(not k and potential>0);any_day+=int(potential>0)
                worst=20*(after-c)-after
                if worst>peak:peak=worst;peak_date=date
                if r is not None:
                    require(worst<=19*r and reserve>=0 and reserve+worst==19*r,"risk limit")
                marks=split(today,outcomes)
                row=dict(delay=D,r=R,date=date,opportunities=size,eligible=eligible_days[j],technical=size-eligible_days[j],
                         proposed=potential,threshold_abstained=eligible_days[j]-potential,capacity_blocked=potential-k,
                         answered=k,due=len(due),new_C=update["C"],new_M=update["M"],new_U=update["U"],
                         N_before=n,C_before=c,M_before=m,U_before=n-c-m,
                         capacity_before=None if pre is None else pre//19,N_end=after,C_end=c,M_end=m,U_end=after-c-m,
                         slack_units=reserve,worst_excess_units=worst,
                         final_C_day=marks["C"],final_M_day=marks["M"],final_U_day=marks["U"])
                same(next(tab["daily"]),row,"daily")
            cp=next(tab["checkpoints"])
            require(cp["delay"]==D and cp["r"]==R and int(cp["days"])==len(dates),"checkpoint key")
            journal=out/"journals"/f"d{D}_r{R}.txt"
            require(hashlib.sha256(journal.read_bytes()).hexdigest()==cp["sha256"],"journal bytes")
            group[D,R]=accepted
            totals=[]
            for fund in sorted(members):
                keys=per_member[fund]
                z=split(keys,outcomes)
                totals.append(len(keys))
                row=dict(delay=D,r=R,code=fund,board=members[fund],opportunities=len(dates),
                         eligible=by_fund[fund],proposed=proposed_fund[fund],answered=len(keys),
                         correct=z["C"],wrong=z["M"],unknown=z["U"])
                same(next(tab["funds"]),row,"fund")
            top=sum(sorted(totals,reverse=True)[:10])
            z=split(accepted,outcomes)
            n=len(accepted);C=z["C"];M=z["M"];U=z["U"]
            plus=sum(sign[k]>0 for k in accepted)
            low=20*M-n;high=20*(M+U)-n
            cap=None if r is None or not n else min(Fraction(1),Fraction(n+19*r,20*n))
            row=dict(delay=D,r=R,days=len(dates),funds=size,opportunities=expected_slots,eligible=eligible,
                     eligible_positive=count[1],eligible_negative=count[-1],eligible_parity=count[0],
                     technical=expected_slots-eligible,proposed=total,threshold_abstained=eligible-total,
                     blocked=total-n,active_abstention=eligible-n,answered=n,answered_positive=plus,answered_negative=n-plus,
                     coverage_all=ratio(n,expected_slots),coverage_eligible=ratio(n,eligible),
                     answer_fraction_of_proposals=ratio(n,total),now_C=c,now_M=m,now_U=n-c-m,now_not_due=n-len(closed),
                     now_due_unknown=len(closed)-c-m,post_horizon_released=C+M-c-m,final_C=C,final_M=M,final_U=U,
                     verified_accuracy=ratio(C,C+M),accuracy_low=ratio(C,n),accuracy_high=ratio(C+U,n),
                     error_rate_high=ratio(M+U,n),guaranteed_error_cap=cap,
                     loss_low=ratio(expected_slots+low,20),loss_high=ratio(expected_slots+high,20),
                     excess_low=ratio(low,20),excess_high=ratio(high,20),
                     excess_low_per_opportunity=ratio(low,20*expected_slots),
                     excess_high_per_opportunity=ratio(high,20*expected_slots),
                     now_excess_low=ratio(20*m-n,20),now_excess_high=ratio(20*(n-c)-n,20),
                     peak_worst_excess=ratio(peak,20),first_peak_date=peak_date,zero_answer_days=zero,
                     longest_zero_run=longest,days_with_proposals=any_day,days_partly_or_fully_blocked=blocked,
                     days_blocked_all=all_blocked,never_answered_funds=totals.count(0),top10_count=top,
                     top10_share=ratio(top,n),remaining_slots=None if reserve is None else reserve//19)
            same(next(tab["summary"]),row,"summary")
            require(r is None or ((n==total)==(r>=r_star)),"all-or-not minimum")
    for table in tab.values():require(next(table,None) is None,"leftover output")
    unique=set()
    for actual in read(out/"paired.csv"):
        x=(actual["delay_a"],actual["r_a"]);y=(actual["delay_b"],actual["r_b"])
        require(x!=y and tuple(sorted((x,y))) not in unique,"duplicate joint pair")
        unique.add(tuple(sorted((x,y))))
        A,B=group[x],group[y];n,m=len(A),len(B)
        joint,extra_a,extra_b=split(A&B,outcomes),split(A-B,outcomes),split(B-A,outcomes)
        delta=extra_a["M"]-extra_b["M"]
        al=ah=None
        if n and m:
            const=Fraction((joint["C"]+extra_a["C"])*m-(joint["C"]+extra_b["C"])*n,m*n)
            unknown=[(joint["U"],m-n),(extra_a["U"],m),(extra_b["U"],-n)]
            al=const+sum(Fraction(freq*min(0,coef),m*n) for freq,coef in unknown)
            ah=const+sum(Fraction(freq*max(0,coef),m*n) for freq,coef in unknown)
        row=dict(delay_a=x[0],r_a=x[1],delay_b=y[0],r_b=y[1],n_a=n,n_b=m,both=len(A&B),
                 both_unknown=joint["U"],a_only_unknown=extra_a["U"],b_only_unknown=extra_b["U"],
                 known_wrong_delta=delta,excess_delta_low=ratio((delta-extra_b["U"])*20-n+m,20),
                 excess_delta_high=ratio((delta+extra_a["U"])*20-n+m,20),
                 accuracy_delta_low=al,accuracy_delta_high=ah)
        same(actual,row,"common unknown")
    require(len(unique)==153 and len(group)==18,"pair grid")
    print("PASS independent replay",len(dates),"dates",total,"proposals",len(unique),"pairs")
    return {k:len(x) for k,x in group.items()}

if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("inputs",type=Path)
    p.add_argument("outputs",type=Path)
    p.add_argument("policy",choices=["z","tail","mix"])
    options=p.parse_args()
    verify(options.inputs,options.outputs,options.policy)
