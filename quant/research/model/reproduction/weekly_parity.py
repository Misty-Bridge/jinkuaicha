"""Replay synthetic rolling fits, optionally comparing two separately built CLIs."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile


def synthetic(n,p,hidden=False,duplicate=False):
    def rows():
        for i in range(n):
            x=[(((i+11)*(j*j*13+317)+j*7+i*i)%911-455)*1e-5 for j in range(p)]
            if duplicate:
                x[-1]=x[0]
            y=.63*x[0]+.27*x[3%p]+.10*x[5%p]+(i%3-1)*1e-6
            yield f"{1000+i*2} {1601 if hidden and i==n-1 else 1001+i*2} "+" ".join(
                format(v,".17g") for v in [y,*x])+"\n"
    return "".join(rows()).encode("ascii")


def check(flag,key):
    if not flag:
        raise ValueError(key)


def run(exe,folder):
    results={}
    def fit(name,obs,p,n,*,code=0,prior=None):
        series=f"synthetic.{p}"
        start=1700 if prior else 1600
        args=[exe,series,str(start),str(start+100),str(p)]
        if prior:
            args.append(folder/prior)
        process=subprocess.run(args,input=obs,capture_output=True,check=False,cwd=folder)
        out=process.stdout
        check(process.returncode==code and not process.stderr,(name,process.returncode))
        version=""
        if code==0:
            tokens=out.splitlines()[0].split()
            check(len(tokens)==10 and tokens[0]==b"week" and int(tokens[5])==n,name)
            check(re.fullmatch(rb"[0-9a-f]{64}",tokens[4]),name)
            check(out.count(b"\nouter ")==64 and b"\ncls ok " in out,name)
            version=tokens[4].decode()
            (folder/name).write_bytes(out)
            check(out.count(tokens[4])==1,name)
            out=out.replace(tokens[4],b"<version>",1)
        elif code==3:
            check(b"\ncls short " in out and b"\nouter " not in out,name)
        else:
            check(not out,name)
        results[name]={"exit":code,"version":version,"normalized_sha256":hashlib.sha256(out).hexdigest(),
                       "input_sha256":hashlib.sha256(obs).hexdigest(),"output_bytes":len(process.stdout)}
    fit("short",synthetic(125,2),2,125,code=3)
    fit("minimum",synthetic(126,2),2,126)
    fit("duplicate",synthetic(252,8,duplicate=True),8,252)
    fit("week_a",synthetic(252,12),12,252)
    fit("week_b",synthetic(270,12),12,252,prior="week_a")
    fit("censored",synthetic(252,12,hidden=True),12,251)
    fit("wide",synthetic(252,100),100,252)
    fit("malformed",b"1 2 0 1\n",2,None,code=2)
    fit("order",synthetic(128,2)+synthetic(1,2),2,None,code=2)
    fit("prior_dim",synthetic(252,8),8,None,code=2,prior="week_a")
    return results


if __name__=="__main__":
    parser=argparse.ArgumentParser()
    parser.add_argument("model",type=Path)
    parser.add_argument("--reference",type=Path,help="compare an independent build; ignore only its version digest")
    parser.add_argument("--out",type=Path)
    opts=parser.parse_args()
    table=[]
    for cli in [opts.model,opts.reference or opts.model]:
        with tempfile.TemporaryDirectory(prefix="weekly-") as folder:
            table.append(run(cli.resolve(strict=True),Path(folder)))
    changed=[]
    for name,r in table[0].items():
        t=table[1][name]
        check({**r,"version":""}=={**t,"version":""},name)
        if r["version"]!=t["version"]:
            changed.append(name)
    check(opts.reference or not changed,"version drift")
    if opts.out:
        with opts.out.open("x",encoding="utf-8") as f:
            json.dump({"cases":table,"changed_versions":changed},f,sort_keys=True,indent=2)
    print("PASS",len(table[0]),"synthetic comparisons,",len(changed),"distinct version IDs")
