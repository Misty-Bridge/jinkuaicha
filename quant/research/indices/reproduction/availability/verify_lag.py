"""Independent, read-only validation of the V3 study design. No labels or prices of funds."""
from datetime import date, datetime, timedelta, timezone
from decimal import Decimal
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from study_pin import study_pin
from collections import Counter
import csv
import hashlib
import json

if not __debug__:
    raise RuntimeError("do not disable assertions")

root = Path(sys.argv[1])
early = root / "early-v3"
lag = Path(sys.argv[2]) if len(sys.argv) > 2 else root / "early-v3-lagBond1"
sha = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()
bj = timezone(timedelta(hours=8))
PARENT = study_pin("prior_manifest")
LAG = study_pin("lag_returns")
C = study_pin("lag_clock")

def rows(p):
    with p.open(encoding="utf8", newline="") as fp:
        return list(csv.DictReader(fp))

def audit(folder):
    h = sha(folder / "manifest.json")
    assert (folder / "manifest.sha256").read_text().strip() == h + "  manifest.json"
    data = json.loads((folder / "manifest.json").read_bytes())
    assert data["formal_eligible"] is False and data["label_inputs"] is False
    assert data["evidence"] == "scenario" and data["measured_day_publication"] is None
    for key, value in data["sha256"].items():
        assert sha(folder / key) == value
    return data, h

m, h1 = audit(early)
l, h2 = audit(lag)
assert h1 == PARENT == l["parent_manifest_sha256"]
assert l["sha256"] == {"price12_lagBond1.csv": LAG, "bond_clock.csv": C}
assert l["parent_returns_sha256"] == m["sha256"]["price12.csv"]
assert l["clock_sha256"] == m["sha256"]["clock.csv"]
assert l["calendar_counts"] == m["calendar_counts"]
assert l["unit"] == m["unit"] == "arithmetic return in decimal units, CNY"
series = {s: m["parents"][s]["order"].split(",") for s in ["price", "total", "bond"]}
assert l["shifted"] == series["bond"] and l["lag_domestic_sessions"] == 1
p8, t8, p12, clock = [rows(early / (name + ".csv")) for name in ["price8", "total8", "price12", "clock"]]
b, t = [rows(lag / (name + ".csv")) for name in ["price12_lagBond1", "bond_clock"]]
assert all(len(z) == 1457 for z in [p8, t8, p12, clock, b, t])
assert list(b[0]) == list(p12[0]) == ["date"] + series["price"] + series["bond"]
assert list(t8[0]) == ["date"] + series["total"]
assert list(p8[0]) == ["date"] + series["price"]
days = [r["date"] for r in clock]
assert sorted(set(days)) == days and days[0] == "2018-01-02" and days[-1] == "2023-12-29"
levels = {}
for tag in series:
    parent = root / "extra" / "v1" / tag
    assert sha(parent / "manifest.json") == m["parents"][tag]["manifest_sha256"]
    source = json.loads((parent / "manifest.json").read_bytes())
    assert sha(parent / "levels.csv") == source["sha256"]["levels.csv"]
    levels[tag] = rows(parent / "levels.csv")[:len(days)]
    assert days == [x["date"] for x in levels[tag]]

n = Counter()
for i, d in enumerate(days):
    stamp = d.replace("-", "")
    prior = days[i - 1] if i else ""
    older = days[i - 2] if i > 1 else ""
    assert date.fromisoformat(d).weekday() <= 4
    assert all(panel[i]["date"] == d for panel in [p8, t8, p12, b, t])
    assert t[i]["prior_date"] == t[i]["bond_to"] == clock[i]["prior_date"] == prior
    assert t[i]["bond_from"] == older
    assert t[i]["bond_end_proxy_bj"] == (prior.replace("-", "") + "150000" if prior else "")
    assert t[i]["split"] == clock[i]["split"] == ("warmup" if d < "2019" else "calibration" if d < "2021" else "test")
    assert t[i]["visible_proxy_bj"] == clock[i]["visible_proxy_bj"] == stamp + "150500"
    seconds = int(datetime.fromisoformat(d + "T15:05").replace(tzinfo=bj).timestamp())
    assert seconds == int(clock[i]["visible_proxy_utc_s"]) == int(clock[i]["end_utc_s"]) + 300
    assert t[i]["bond_published_at"] == t[i]["measured_received_at"] == ""
    assert clock[i]["published_at"] == clock[i]["measured_received_at"] == ""
    assert t[i]["status"] == ("scenario_only" if i > 1 else "no_prior_return")
    if prior and prior[:4] != d[:4]:
        n["year_cross"] += 1
    if prior and (date.fromisoformat(d) - date.fromisoformat(prior)).days >= 7:
        n["holiday_gap"] += 1
    for group, keys in series.items():
        original = t8 if group == "total" else p12
        for k in keys:
            if group == "bond":
                assert b[i][k] == (p12[i-1][k] if i else "")
                if i >= 2:
                    independent = Decimal(levels[group][i-1][k]) / Decimal(levels[group][i-2][k]) - 1
                    assert abs(Decimal(b[i][k]) - independent) < Decimal("1e-14")
                    n["lag_returns"] += 1
                else:
                    assert b[i][k] == ""
            if group == "price":
                assert b[i][k] == p12[i][k] == p8[i][k]
            if i:
                independent = Decimal(levels[group][i][k]) / Decimal(levels[group][i-1][k]) - 1
                assert abs(Decimal(original[i][k]) - independent) < Decimal("1e-14")
                n[group] += 1
            else:
                assert original[i][k] == ""
    n[t[i]["split"]] += 1
    n["complete"] += int(all(b[i].values()))
assert n["complete"] == 1455 and n["lag_returns"] == 5820
print("PASS", h2, json.dumps(n, sort_keys=True))
