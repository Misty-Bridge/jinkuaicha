"""No labels, no fund prices, no selector output. Validate V3-S inputs only."""
import csv
import json
import sys
from collections import Counter
from decimal import Decimal
from datetime import datetime, timezone, timedelta
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from study_pin import study_pin
from hashlib import sha256

if not __debug__:
    raise RuntimeError("assertions required")
root = Path(sys.argv[1])
data = Path(sys.argv[2]) if len(sys.argv)>2 else root/"early-v3s"
sha = lambda p:sha256(p.read_bytes()).hexdigest()
m = json.loads((data/"manifest.json").read_bytes())
assert sha(data/"manifest.json") == (data/"manifest.sha256").read_text().split()[0]
assert m["sha256"] == json.loads((root/"early-v3s/manifest.json").read_bytes())["sha256"]
assert sha(root/"early-v3s/manifest.json") == study_pin("holdout_manifest")
assert m["primary"]=="price8.csv" and not m["formal_eligible"] and not m["label_inputs"]
assert all(sha(data/file)==key for file,key in m["sha256"].items())
def read(p):
    with p.open(newline="",encoding="utf8") as fp:
        return list(csv.DictReader(fp))
p,t,l,c,b = [read(data/(x+".csv")) for x in ("price8","price12","price12_lagBond1","clock","bond_clock")]
assert len(p)==len(t)==len(l)==len(c)==len(b)==726
days=[row["date"] for row in c]
assert sorted(set(days))==days and days[0]=="2022-01-04" and days[-1]=="2024-12-31"
assert Counter(day[:4] for day in days)=={"2022":242,"2023":242,"2024":242}
groups={}
for group in ("price","bond"):
    folder=root/"extra/v1"/group
    assert sha(folder/"manifest.json")==m["sources"][group]["manifest_sha256"]
    assert sha(folder/"levels.csv")==json.loads((folder/"manifest.json").read_bytes())["sha256"]["levels.csv"]
    groups[group]=[r for r in read(folder/"levels.csv") if "2022"<=r["date"]<"2025"]
    assert days==[r["date"] for r in groups[group]]
assert list(t[0])==list(l[0])==list(p[0])+m["shifted"]
checked=0
for i,day in enumerate(days):
    assert all(z[i]["date"]==day for z in (p,t,l,c,b))
    assert c[i]["split"]==b[i]["split"]=={"2022":"warmup","2023":"calibration","2024":"test"}[day[:4]]
    s=int(datetime.fromisoformat(day+"T15:05:00+08:00").timestamp())
    assert s==int(c[i]["visible_proxy_utc_s"])==int(c[i]["end_utc_s"])+300
    assert b[i]["visible_proxy_bj"]==c[i]["visible_proxy_bj"]==day.replace("-","")+"150500"
    assert b[i]["bond_to"]==c[i]["prior_date"]==(days[i-1] if i else "")
    assert b[i]["bond_from"]==(days[i-2] if i>1 else "")
    assert c[i]["published_at"]==c[i]["measured_received_at"]==b[i]["bond_published_at"]==b[i]["measured_received_at"]==""
    for group,levels in groups.items():
        for key in m["sources"][group]["order"].split(","):
            if group=="price":
                assert p[i][key]==t[i][key]==l[i][key]
            else:
                assert l[i][key]==(t[i-1][key] if i else "")
            if i:
                assert abs(Decimal(t[i][key])-(Decimal(levels[i][key])/Decimal(levels[i-1][key])-1))<Decimal("1e-14")
                checked+=1
            else:
                assert t[i][key]==""
for name, folder, new, skip in [("price8","early-v3",p,1), ("price12","early-v3",t,1), ("price12_lagBond1","early-v3-lagBond1",l,2)]:
    old=[r for r in read(root/folder/(name+".csv")) if "2022"<=r["date"]<"2024"]
    assert len(old)==484 and old[skip:]==new[skip:484]
print("PASS 726 dates, 242/242/242, decimal",checked,"lags",724*4,"overlap boundaries explicit")
