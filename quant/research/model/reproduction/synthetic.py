"""No third-party Python packages. Run the C++ tools on invented data only."""
import argparse
import csv
import hashlib
import json
import math
from pathlib import Path
import subprocess
import tempfile


def require(ok):
    if not ok:
        raise ValueError("synthetic replay invariant failed")


def lock(root,name,paths):
    mapping={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in sorted(paths)}
    require(mapping)
    with (root/name).open("x",encoding="utf-8") as f:
        json.dump(mapping,f,sort_keys=True)
    return mapping


def check(root,mapping):
    require(all(hashlib.sha256((root/k).read_bytes()).hexdigest()==h for k,h in mapping.items()))


def rows(p):
    with p.open(encoding="utf-8",newline="") as f:
        return list(csv.DictReader(f))


def replay(tools,root):
    maker,nav,measure,choose,cross=tools
    def run(*args):
        subprocess.run([str(x) for x in args],check=True,cwd=root)
    a,b=root/"nav",root/"cross"
    run(maker,"design",root)
    inputs={r:lock(r,"projection.json",r.iterdir()) for r in (a,b)}
    lock(a,"engine.json",tools)
    run(nav,"lock",a)
    run(choose,"lock",b)
    navmap=lock(a,"locked-decisions.json",[*a.glob("*.choices"),*a.glob("*.pairs"),*a.glob("*.audit")])
    mask=lock(b,"answers.json",[*b.glob("*.chosen"),*b.glob("*.status")])
    require(len(navmap)==12 and len(mask)==4)
    for r,values in inputs.items():
        check(r,values)
    run(maker,"settle",root)
    lock(a,"labels.json",a.glob("*.outcomes"))
    lock(b,"outcomes.json",b.glob("*.target"))
    check(a,navmap)
    check(b,mask)
    run(measure,a,a/"score")
    run(cross,b,b/"score")
    panel=rows(a/"score"/"summary.csv")
    effects=rows(b/"score"/"contrasts.csv")
    require(len(panel)==870 and len(effects)>=396)
    for r in panel:
        require(int(r["full"])==int(r["unavailable"])+int(r["active_refusal"])+int(r["answers"]))
        require(int(r["outputs"])==int(r["scored"])+int(r["unscored"]))
    valid=0
    for r in rows(b/"score"/"daily.csv"):
        if int(r["k"]):
            require(float(r["D_low"])<=float(r["D_high"]))
            if math.isfinite(float(r["D_observed"])):
                require(abs(float(r["D_observed"])-float(r["U_observed"])-float(r["V_observed"]))<1e-8)
                valid+=1
    require(valid>0)
    results=sorted([*a.glob("score/*.csv"),*b.glob("score/*.csv")])
    require(len(results)==12)
    print("PASS 870 NAV summaries, four cells, both replacement paths and full-date intervals")
    print("Synthetic tables sha256",hashlib.sha256(b"".join(p.read_bytes() for p in results)).hexdigest())


if __name__=="__main__":
    p=argparse.ArgumentParser()
    p.add_argument("tools",nargs=5,type=Path)
    p.add_argument("--out",type=Path)
    cfg=p.parse_args()
    tools=[path.resolve(strict=True) for path in cfg.tools]
    if cfg.out is None:
        with tempfile.TemporaryDirectory(prefix="synthetic-") as folder:
            replay(tools,Path(folder))
    else:
        cfg.out.mkdir(exist_ok=False)
        replay(tools,cfg.out.resolve())
