"""Independent Shanghai-extension input audit only, never reads a fund or a score."""
import csv
import json
import sys
from collections import Counter
from decimal import Decimal
from datetime import datetime
from zoneinfo import ZoneInfo
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from study_pin import study_pin
from hashlib import sha256

if not __debug__:
    raise RuntimeError("assertions required")
root=Path(sys.argv[1])
dataset=Path(sys.argv[2]) if len(sys.argv)>2 else root/"early-shanghai"
manifest=json.loads((dataset/"manifest.json").read_bytes())
base=root/"early-shanghai/manifest.json"
assert sha256(base.read_bytes()).hexdigest()==study_pin("shanghai_manifest")
assert manifest["sha256"]==json.loads(base.read_bytes())["sha256"]
assert not manifest["formal_eligible"] and not manifest["label_inputs"]
for name,digest in manifest["sha256"].items():
    assert sha256((dataset/name).read_bytes()).hexdigest()==digest

def read(f):
    with f.open(encoding="utf8",newline="") as fp:
        return list(csv.DictReader(fp))
def source(code):
    folder=root/("probe-2015" if code in ("399006","000852","000061") else "additional-2015")
    raw=(folder/(code+".json")).read_bytes()
    receipt=(folder/(code+".receipt.json")).read_bytes()
    sr=next(r for r in manifest["sources"] if r["series"][2:]==code)
    assert sha256(raw).hexdigest()==sr["input_sha256"]
    assert sha256(receipt).hexdigest()==sr["receipt_sha256"]
    obj=json.loads(raw,parse_float=Decimal)["data"]
    if code=="399006":
        assert obj["indexCode"]==code
        return {r[0]:Decimal(r[5]) for r in obj["data"]}
    assert all(r["indexCode"]==code for r in obj)
    return {datetime.strptime(r["tradeDate"],"%Y%m%d").date().isoformat():Decimal(r["close"])
            for r in obj if r["tradeDate"]!="20150101"}
def epoch(when):
    return int(datetime.strptime(when,"%Y%m%d%H%M%S").replace(tzinfo=ZoneInfo("Asia/Shanghai")).timestamp())

points,p8,p12,lag,clock,bclock,flags=[read(dataset/(n+".csv")) for n in
    ("levels12","price8","price12","price12_lagBond1","clock","bond_clock","year_roles")]
ids=manifest["columns"]
assert list(p8[0])==["date"]+ids[:8]
assert list(points[0])==list(p12[0])==list(lag[0])==["date"]+ids
days=[r["date"] for r in clock]
assert days==sorted(set(days)) and len(days)==1462
metal=json.loads((root/"commodity/SHFECIIM.dat").read_bytes())["ci_data"]["data"]
assert sorted(r[0] for r in metal if "20150101"<=r[0]<"20210101")==[d.replace("-","") for d in days]
assert all([r["date"] for r in z]==days for z in (points,p8,p12,lag,bclock,flags))
for id in ids:
    series=source(id[2:])
    assert sorted(series)==days[:732]
    col="price" if id in ids[:8] else "bond"
    series.update({r["date"]:Decimal(r[id]) for r in read(root/"extra/v1"/col/"levels.csv")
                   if r["date"]<"2021"})
    assert sorted(series)==days
    for i,d in enumerate(days):
        assert series[d]==Decimal(points[i][id])>0
        if id in ids[:8]:
            assert p12[i][id]==p8[i][id]==lag[i][id]
        else:
            assert lag[i][id]==(p12[i-1][id] if i else "")
        if not i:
            assert p12[i][id]==""
        else:
            assert abs(series[d]/series[days[i-1]]-1-Decimal(p12[i][id]))<Decimal("1e-14")
for i,d in enumerate(days):
    short={"2016-01-04":"133300","2016-01-07":"095800"}.get(d,"150000")
    end=d.replace("-","")+short
    decision=d.replace("-","")+"150500"
    assert end==clock[i]["end_bj"]==flags[i]["equity_end_bj"]
    assert decision==clock[i]["visible_proxy_bj"]==bclock[i]["visible_proxy_bj"]
    assert epoch(end)==int(clock[i]["end_utc_s"]) and epoch(decision)==int(clock[i]["visible_proxy_utc_s"])
    assert clock[i]["published_at"]==clock[i]["measured_received_at"]==""
    assert bclock[i]["bond_to"]==clock[i]["prior_date"]==(days[i-1] if i else "")
    assert bclock[i]["bond_from"]==(days[i-2] if i>1 else "")
    assert clock[i]["split"]==("warmup" if d<"2016" else "calibration" if d<"2017" else "test")
assert Counter(r["analysis_stratum"] for r in flags)=={"pretest":488,"new_2017":244,"reused_2018_2020":730}
for label,reader,folder,skip in [("price8",p8,"early-v3",1),("price12",p12,"early-v3",1),
                                ("price12_lagBond1",lag,"early-v3-lagBond1",2)]:
    original=read(root/folder/(label+".csv"))
    assert original[skip:730]==reader[732+skip:]
print("PASS Shanghai 1462 dates incl two circuit breakers, 17544 levels, 17532 returns, 5840 lagged returns, 244+730 test dates")
