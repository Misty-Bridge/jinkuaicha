"""Offline CLI smoke tests on hand-built data. No trained file or Python dependencies."""
import argparse
import csv
import hashlib
from pathlib import Path
import subprocess
import tempfile

def require(ok):
    if not ok:
        raise AssertionError("synthetic cli invariant")

def demo():
    knots=[0,.125,.25,.5,.75,1.,1.25,1.5,2.,2.5,3.,4.,6.,8.,12.,16.,32.,64.]
    plus=[int(1>=x) for x in knots]+[0]*18
    minus=[0]*18+[int(1>=x) for x in knots]
    center=[(a+b)/2 for a,b in zip(plus,minus)]
    def emit(x):
        return " ".join(str(a) for a in x)
    m=["RF21 1 64 13 36 8 256 9 20261230 512","GRID "+emit(knots),"MEAN "+emit(center)]
    for i in range(64):
        m.extend([f"TREE {i} 3","N 0 512 0 0.5 1 2","L 1 256 "+emit(plus),"L 2 256 "+emit(minus)])
    return ("\n".join(m+["END"])+"\n").encode("ascii"),plus,minus,center

def run(cli,p):
    text,plus,minus,center=demo()
    model=p/"demo.txt"
    model.write_bytes(text)
    pin=hashlib.sha256(text).hexdigest()
    def invoke(*args,ok=True,h=pin):
        complete=subprocess.run([cli,model,h,*args],capture_output=True)
        require((complete.returncode==0)==ok)
        return complete.stdout
    got=invoke("--mean").decode().strip()
    require([float(x) for x in got.split(",")]==center)
    invoke("--mean",h="0"*64,ok=False)
    header="date,code,reason,q,qh,mae,log_low,log_high,q_n,lag,cls,anchor,plus,minus"
    records=[
        "20230103,000001,ok,1,1,1,-1,1,60,1,1,1,0,0",
        "20230104,000001,ok,2,1,1,-1,1,126,1,1,1,0,0",
        "20230105,000001,ok,nan,nan,nan,nan,nan,59,1,1,1,0,0",
        "20230106,000001,stale,1,1,1,-1,1,80,6,nan,1,nan,nan",
        "20230109,000001,ok,1,1,1,-1,1,60,1,1,1,0,inf",
        "20230110,000001,ok,1,1,1,-1,1,60,1,1,1,,0",
    ]
    src=p/"marks.csv"
    src.write_text("\n".join([header]+records)+"\n",encoding="ascii")
    dst=p/"score.csv"
    invoke(src,dst)
    fixed=dst.read_bytes()
    with dst.open(encoding="ascii",newline="") as f:
        rows=list(csv.reader(f))
    require(len(rows)==7 and all(len(r)==39 for r in rows))
    require([row[2] for row in rows[1:]]==["ok","ok","history_short","source_invalid",
                                         "feature_invalid","feature_invalid"])
    require(all(row[1]=="000001" for row in rows[1:]))
    require([float(x) for x in rows[1][3:]]==plus)
    require([float(x) for x in rows[2][3:]]==minus)
    require(not any(x for row in rows[3:] for x in row[3:]))
    invoke(src,dst,ok=False)
    require(dst.read_bytes()==fixed)
    cases=[[header+",extra",records[0]+",1"],[header,records[0],records[0]],
           [header,records[0].replace("20230103","20230230")],
           [header,records[0].replace("000001","not_a_code")],[header],[header,"1,2,3"]]
    for i,case in enumerate(cases):
        bad=p/f"bad{i}.csv"
        out=p/f"fail{i}.csv"
        bad.write_text("\n".join(case)+"\n",encoding="ascii")
        invoke(bad,out,ok=False)
        require(not out.exists())
    print("PASS projected inputs, missing values, invalid schema, duplicate keys, digest, no overwrite")
if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("native",type=Path)
    opts=parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="rf21-csv-") as t:
        run(opts.native.resolve(strict=True),Path(t))
