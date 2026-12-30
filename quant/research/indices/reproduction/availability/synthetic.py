"""Offline checks using only program constants and invented returns.

python3 synthetic.py CHECK_BUILD_DIR [ELF_LOADER --library-path LIBS]
No network, real input files, model, external policy or persistent output.
"""
import csv
from datetime import date, timedelta
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

if not __debug__ or len(sys.argv)<2:
    raise SystemExit(__doc__)
build = Path(sys.argv[1]).resolve(strict=True)
prefix = sys.argv[2:]
src = Path(__file__).resolve().parents[1]
columns = {
    "price":"sh000300,sh000016,sh000905,sh000852,sz399006,sh000928,sh000932,sh000933",
    "bond":"sh000012,sh000013,sh000022,sh000061",
    "total":"csiH00300,csiH00016,csiH00905,csiH00852,cni399606,csiH00928,csiH00932,csiH00933",
}
ranges = []
for file in [src/"issuer_archive.inc", src.parent/"cn_calendar.hpp"]:
    ranges += re.findall(r"\{(20[0-9]{6}),(20[0-9]{6})\}", file.read_text(encoding="utf8"))
d, dates = date(2018,1,2), []
while d<=date(2024,12,31):
    if d.weekday()<5 and not any(a<=d.strftime("%Y%m%d")<=b for a,b in ranges):
        dates.append(d.isoformat())
    d+=timedelta(days=1)
assert len(dates)==1699 and dates[1456]=="2023-12-29"
digest = lambda raw: sha256(raw).hexdigest()
read = lambda path: list(csv.reader(path.read_text().splitlines()))
encoded = lambda doc: (json.dumps(doc, sort_keys=True, separators=(",",":"))+"\n").encode()

with TemporaryDirectory(prefix="synthetic-index-clock-") as tmp:
    work = Path(tmp)
    lock_file = work/"test-only.json"
    lock = {"schema":"index.replay.lock.v1","sha256":{},"control":{}}
    pins = lock["sha256"]
    env = os.environ.copy()
    env.pop("INDEX_REPLAY_LOCK",None)
    env.pop("INDEX_REPLAY_SHA256",None)

    def run(name,*args,want=0):
        p = subprocess.run([*prefix,build/name,*args],cwd=work,env=env,timeout=40,capture_output=True)
        assert p.returncode==want,(name,p.returncode,p.stderr[:180])
        return p.stdout

    def store_test_pins():
        wire = encoded(lock)
        lock_file.write_bytes(wire)
        env.update(INDEX_REPLAY_LOCK=str(lock_file), INDEX_REPLAY_SHA256=digest(wire))

    extra = work/"extra/v1"
    for j,(kind,header) in enumerate(columns.items()):
        folder = extra/kind
        folder.mkdir(parents=True)
        n = len(header.split(","))
        lines = ["date,"+header,dates[0]+","*n]
        for i,d in enumerate(dates[1:],1):
            xs = [format((((i*k+11*j)%25)-12)/10000,".4f") for k in range(1,n+1)]
            lines.append(d+","+",".join(xs))
        wire = ("\n".join(lines)+"\n").encode()
        metadata = encoded({"evidence":"retrospective","series":["synthetic_only"],
                            "sha256":{"returns.csv":digest(wire)}})
        (folder/"returns.csv").write_bytes(wire)
        (folder/"manifest.json").write_bytes(metadata)
        pins[kind+"_returns"]=digest(wire)
        pins[kind+"_manifest"]=digest(metadata)

    first = work/"early-v3"
    run("index_freeze", extra, first, want=1)
    store_test_pins()
    lock_file.write_bytes(lock_file.read_bytes()+b"\n")
    run("index_freeze", extra, first, want=1)
    store_test_pins()
    parent = extra/"price/returns.csv"
    original = parent.read_bytes()
    parent.write_bytes(original+b"\n")
    run("index_freeze",extra,first,want=1)
    parent.write_bytes(original)
    run("index_freeze",extra,first)
    run("index_freeze",extra,first,want=1)
    pins["prior_manifest"]=digest((first/"manifest.json").read_bytes())
    store_test_pins()
    shifted = work/"early-v3-lagBond1"
    run("index_lag_bonds",first,shifted)
    pins["lag_manifest"]=digest((shifted/"manifest.json").read_bytes())
    store_test_pins()
    second = work/"early-v3s"
    run("index_freeze_s",work,second)
    for source,lagged,n in [(first,shifted,1457),(second,second,726)]:
        base = read(source/"price12.csv")[1:]
        lag = read(lagged/"price12_lagBond1.csv")[1:]
        pure = read(source/"price8.csv")[1:]
        clock = read(source/"clock.csv")[1:]
        assert n==len(base)==len(pure)==len(lag)==len(clock)
        assert all(x=="" for x in base[0][1:])
        for i,row in enumerate(lag):
            assert row[:9]==pure[i]==base[i][:9]
            assert row[9:]==(base[i-1][9:] if i else [""]*4)
            tag=row[0].replace("-","")
            assert clock[i][3:5]==[tag+"150000",tag+"150500"] and clock[i][7:9]==["",""]

    # Positive correlation within a family may link equal columns. Never
    # remove a negative or out-of-family exposure merely for that reason.
    panel=work/"screen"
    panel.mkdir()
    ids=[f"sh{i:06d}" for i in range(1,7)]
    catalog="id,group,name\n"+"".join(f"{s},{'industry' if i==3 else 'broad'},example\n"
                                       for i,s in enumerate(ids))
    (panel/"catalog.csv").write_text(catalog)
    history=["date,"+",".join(ids)]
    for i,d in enumerate(dates[-128:]):
        x=(i%9-4)/10000
        history.append(f"{d},{x},{x},{-x},{x},0,"+("" if i==1 else str(x)))
    def inspect(lines,error=0):
        (panel/"returns.csv").write_text("\n".join(lines)+"\n")
        raw=run("index_screen",panel,dates[-2],"126","10",want=error)
        return json.loads(raw) if not error else None
    sample=inspect(history)
    assert [m["reason"] for m in sample["members"]]==["kept","duplicate","kept","kept","constant","missing"]
    assert inspect(history[:-1]+["unread invalid future data"])==sample
    assert inspect(history[0:1]+history[2:])==sample
    inspect(history[:12]+history[13:],2)
    print("PASS synthetic clocks, 2183 daily rows, one-session lag, detached replay record and training-only grouping")
