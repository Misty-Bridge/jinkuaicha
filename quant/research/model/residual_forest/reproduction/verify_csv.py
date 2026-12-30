"""Compare stock CLI order, unscored statuses and probabilities to locked NAV-only inputs."""
import argparse
from collections import Counter
import csv
import json
from pathlib import Path
import numpy as np

def require(ok,name):
    if not ok:
        raise ValueError(name)

def main():
    p=argparse.ArgumentParser()
    p.add_argument("old_root",type=Path)
    p.add_argument("train",type=Path)
    p.add_argument("fit",type=Path)
    p.add_argument("predictions",type=Path)
    p.add_argument("report",type=Path)
    a=p.parse_args()
    data=np.loadtxt(a.train,delimiter=",",skiprows=1,usecols=(0,1),dtype=np.int64)
    keys=data[:,0]*1000000+data[:,1]
    require(np.all(np.diff(keys)>0),"unique and sorted")
    table={int(k):i for i,k in enumerate(keys)}
    ref=np.memmap(a.fit/"reference.f64",mode="r",dtype="<f8",shape=(len(data),36))
    received=np.zeros(len(keys),bool)
    numbers=Counter()
    header=["date","code","status"]+[f"p{i}" for i in range(36)]
    for n in range(12):
        path=a.predictions/f"part-{n}.csv"
        source=a.old_root/f"price8/part-{n}/estimates.csv"
        with source.open(encoding="utf-8",newline="") as orig,path.open(encoding="utf-8",newline="") as out:
            full=csv.reader(orig)
            names=next(full)
            cols=[names.index(k) for k in ("date","code","reason","q_n")]
            raw=csv.reader(out)
            require(next(raw)==header,"CLI header")
            for row,outrow in zip(full,raw,strict=True):
                d,c,reason,count=[row[j] for j in cols]
                require(outrow[:2]==[d,c] and len(c)==6,"raw order")
                require(len(outrow)==len(header),"CLI columns")
                status="source_invalid" if reason!="ok" else "history_short" if int(count)<60 else "ok"
                require(outrow[2]==status,"eligibility")
                numbers[status]+=1
                if status!="ok":
                    require(not any(outrow[3:]),"failed prediction exposed")
                    continue
                x=np.asarray(outrow[3:],np.float64)
                require(np.all((x>=0)&(x<=1)) and np.all(np.diff(x.reshape(2,18),axis=1)<=0),"tails")
                k=int(d)*1000000+int(c)
                if k in table:
                    i=table[k]
                    require(not received[i],"duplicate")
                    require(np.array_equal(x.view(np.uint64),ref[i].view(np.uint64)),"CLI precision")
                    received[i]=True
    require(received.all(),"missing reference key")
    uncond=np.loadtxt(a.predictions/"mean.csv",delimiter=",")
    with (a.fit/"forest.txt").open(encoding="ascii") as f:
        next(f)
        next(f)
        target=np.array(next(f).split()[1:],float)
    require(np.array_equal(uncond,target),"unconditional")
    record={"raw":sum(numbers.values()),"states":numbers,"known_fit":int(received.sum()),
            "identical_probabilities":int(received.sum())*36,"unconditional":36}
    with a.report.open("x",encoding="utf-8") as f:
        json.dump(record,f,indent=2)
    print("PASS",record)
if __name__=="__main__":
    main()
