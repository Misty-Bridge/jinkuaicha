"""Deterministic artificial panel. Never read any historical or market records."""
from datetime import date,timedelta
import csv
import math
from pathlib import Path
import sys
from prepare_c import MEMBERS,PRICES,signature,identity,stage,roster

def save(file,header,rows):
    with file.open('x',encoding='ascii',newline='') as f:
        w=csv.writer(f,lineterminator='\n');w.writerow(header.split(','));w.writerows(rows)

def stamp(d,hh=150500):return int(d.strftime("%Y%m%d"))*1000000+hh

def synth(root,n=48):
    root.mkdir()
    for where in ("A","B","supply","labels"):(root/where).mkdir()
    names=[str(970000+i) for i in range(20)]
    start=date(2032,1,2)
    market=[start+timedelta(days=j) for j in range(n*2)]
    days=[d for d in market if d.weekday()<5][:n]
    raw=[];table=[];dist=[];history=[];checks=set();targets=[]
    prior=[.55*(1-j/20) for _ in range(2) for j in range(18)]
    grp={}
    for j,c in enumerate(names):
        board="ETF" if j<10 else "LOF"
        # Last size ranks overlap across boards and deliberately reverse code ordering.
        grp[c]=(board,110-j%10,int(j%10<7))
        prev=start-timedelta(days=126)
        obs=[prev+timedelta(days=i) for i in range(126)]+days[:-1]
        values=[float(((i+j*7)%25)-12) for i in range(len(obs))]
        for t,e in zip(obs,values):
            history.append((c,t.strftime("%Y%m%d"),stamp(t+timedelta(days=1),80000),e,abs(e)))
        for i,d in enumerate(days):
            number=d.strftime("%Y%m%d");h=obs[i:i+126]
            anchor=h[-1].strftime("%Y%m%d")
            q=sorted(abs(x) for x in values[i:i+126])[113]
            source="ok" if i%31!=0 else "anchor_missing"
            status="ok" if source=="ok" else "source_invalid"
            valid=source=="ok"
            table.append((number,c,board,anchor if valid else 0,source,len(h),q,1 if valid else 0,
                          "1" if valid else "nan",.98 if valid else "nan",1.02 if valid else "nan",
                          "1" if valid else "nan",stamp(h[0]),stamp(h[-1]),stamp(h[-1]+timedelta(days=1),80000)))
            vector=[(.15+.033*((j+i+2*side)%7))*(1-k/19) for side in range(2) for k in range(18)]
            if i%23==1:vector=[.05]*36
            dist.append([number,c,status]+(vector if valid else [""]*36))
            has=(i%19!=1 or j%10<4) and (i+j)%17!=10
            if i%11==2:amount=1.0001
            elif i%29==3:amount=1.0
            elif i%13==4:amount=1.01
            elif (j+i)%21==0:amount=1.10
            else:amount=1.+(-1 if (i+j)%2 else 1)*(.0004+.00045*((i*3+j*2)%12))
            p=f"{amount:.6f}"
            raw.append((c,d,1,.0+1.2,.8,p,1 if has else 0,1 if has else 0,
                        "positive_volume" if has else "missing",int(has)))
            missing=(i+j)%41==6 or i%33==8
            nav=p if (i+j)%13==0 else f"{1+math.sin(i*.8+j*.5)*.004:.7f}"
            targets.append((number,c,"missing" if missing else "ok","" if missing else nav))
            if (i*20+j)%121==8:checks.add((number,c))
            if (d-h[-1]).days>1 and (j+i)%53==0:
                checks.add(((d-timedelta(days=1)).strftime("%Y%m%d"),c))
    save(root/"A/rows.csv","date,code,board,base_date,reason,q_n,q,lag,cls,lo,hi,anchor,first,last,visible",sorted(table))
    save(root/"A/history.csv","code,decision,visible,residual,anchor_error",history)
    save(root/"B/forest.csv", "date,code,status,"+",".join("p"+str(i) for i in range(36)),sorted(dist))
    with (root/"B/mean.csv").open("x",encoding="ascii",newline="") as f:
        csv.writer(f,lineterminator="\n").writerow(prior)
    save(root/"supply/membership.csv",MEMBERS,[(c,*g) for c,g in grp.items()])
    save(root/"supply/price.csv",PRICES,raw)
    save(root/"labels/targets.csv","date,code,status,nav",targets)
    save(root/"labels/events.csv","date,code",sorted(checks))
    src=root/"supply"
    stage(src,signature(src),root/"market",identity(roster(src)),n)

if __name__=="__main__":synth(Path(sys.argv[1]),int(sys.argv[2]))
