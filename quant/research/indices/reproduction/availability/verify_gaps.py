"""Offline mutation tests. Never write to the source archive or invoke collection.
Usage: python3 verify_gaps.py DATA INDEX_ALIGN QA_NAME [ELF_LOADER --library-path LIBRARIES].
"""
from pathlib import Path
import csv
import hashlib
import json
import os
import subprocess
import sys
from tempfile import TemporaryDirectory

if not __debug__ or len(sys.argv) < 4:
    raise SystemExit(__doc__)
data, program = (Path(s).resolve(strict=True) for s in sys.argv[1:3])
name = sys.argv[3]
if not name.replace("-", "").isalnum():
    raise ValueError("unsafe name")
out = data / "qa" / name
if out.parent.is_symlink():
    raise ValueError("unsafe parent")
out.mkdir(parents=True, exist_ok=False)
baseline = data / "alignment-v1"
digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
source = json.loads((baseline / "manifest.json").read_bytes())
assert all(digest(data / k) == v for k,v in source["input_sha256"].items())

def read(path):
    with path.open(encoding="utf8", newline="") as fp:
        return list(csv.DictReader(fp))

def write(path, rows):
    with path.open("w",encoding="utf8",newline="") as fp:
        table = csv.DictWriter(fp,fieldnames=list(rows[0]),lineterminator="\n")
        table.writeheader()
        table.writerows(rows)

def run(work, destination, expected=0):
    proc = subprocess.run([*sys.argv[4:],program,work,destination],capture_output=True,timeout=60)
    assert proc.returncode == expected, (proc.returncode,proc.stderr[:160])
    assert destination.exists() == (expected == 0)

def mutated_market(row):
    return (row["id"],row["local_day"]) in gaps
def mutated_fx(row):
    return (("DEXCHUS",row["fx_day"]) in gaps or
            (row["id"] == "hkHSI" and ("DEXHKUS",row["fx_day"]) in gaps))

gaps = {("hkHSI","2024-12-24"),("SP500","2025-03-10"),
        ("DEXHKUS","2025-05-30"),("DEXCHUS","2025-08-15")}
used = {key:0 for key in gaps}
report = {"deleted_observations":sorted(gaps), "cases":"counterfactual", "formal_eligible":False}
with TemporaryDirectory(dir=out) as folder:
    work = Path(folder)
    for key in source["input_sha256"]:
        target = work/key
        target.parent.mkdir(parents=True,exist_ok=True)
        if key != "full/external.csv":
            target.symlink_to(os.path.relpath(data/key,target.parent))
    fx = work/"full/external.csv"
    ext = read(data/"full/external.csv")
    for row in ext:
        for symbol,d in gaps:
            if row["date"]==d:
                assert row[symbol]
                row[symbol] = ""
                used[symbol,d] += 1
    assert set(used.values()) == {1}
    write(fx,ext)
    trial = work/"trial"
    run(work,trial)
    old, new = (read(r/"asof.csv") for r in (baseline,trial))
    assert len(new) == len(old) == 1914
    rows = {}
    extra_market = extra_fx = 0
    for a,b in zip(old,new):
        for field in ("valuation_day","decision_bj","id","local_session","local_day",
                      "local_event_bj","level_proxy_bj","fx_day","fix_bj","weekly_proxy_bj","fx_proxy_bj"):
            assert a[field] == b[field]
        market, rates = mutated_market(a),mutated_fx(a)
        if market or rates:
            assert a["status"] == "ok"
            assert b["status"] == ("missing_market" if market else "missing_fx")
            assert b["local_level"] == ("" if market else a["local_level"])
            assert b["cny_level"] == ""
            extra_market += int(market)
            extra_fx += int(rates)
        else:
            assert a == b
        rows[b["valuation_day"],b["id"]] = (market,rates)
    assert extra_market==5 and extra_fx==12, (extra_market,extra_fx)
    assert digest(trial/"selection.csv")==digest(baseline/"selection.csv")
    report.update(comparisons=len(new),market_unavailable=extra_market,fx_unavailable=extra_fx)
    for series in ["local_returns.csv","cny_returns.csv","all_returns.csv"]:
        before,after = (read(r/series) for r in (baseline,trial))
        assert len(before)==len(after)==638
        lost=0
        for j,(a,b) in enumerate(zip(before,after)):
            assert a.keys()==b.keys() and a["date"]==b["date"]
            for col,value in b.items():
                symbol = col.removesuffix("_CNY10")
                if symbol not in ("hkHSI","SP500","NASDAQCOM"):
                    assert value == a[col]
                    continue
                periods = [a["date"]] + ([before[j-1]["date"]] if j else [])
                affected = any(rows[d,symbol][0] or (col.endswith("_CNY10") and rows[d,symbol][1])
                               for d in periods)
                if affected:
                    assert a[col]!="" and value==""
                    lost+=1
                else:
                    assert value==a[col]
        report[series]=lost
    assert report["local_returns.csv"] == 7
    assert report["cny_returns.csv"] == report["all_returns.csv"] == 23
    # Corrupt inputs must not publish a seemingly complete archive.
    ext[-1]["DEXCHUS"]="NaN"
    write(fx,ext)
    run(work,work/"invalid",1)
    ext[-1]["DEXCHUS"]=""
    write(fx,ext+[ext[-1]])
    run(work,work/"duplicate",1)
    report["rejected_invalid"]=2
assert all(digest(data / k) == v for k,v in source["input_sha256"].items())
(out/"result.json").write_text(json.dumps(report,sort_keys=True,indent=2)+"\n",encoding="utf8")
print("PASS",report)
