"""Offline date/point audit only. Does not read NAVs, trades or scores.

python3 -X utf8 verify_nontrading.py RESEARCH_ROOT QA_CALENDAR_ROOT
"""
if not __debug__:
    raise RuntimeError("verification requires assertions")
import csv
import hashlib
import json
from datetime import date, timedelta
from decimal import Decimal, getcontext
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from study_pin import study_pin

getcontext().prec = 46
data, reviewed = map(Path, sys.argv[1:3])
declaration = data / "early-v3s"
panel_hash = study_pin("holdout_manifest")
versions = {"2026": study_pin("calendar_2026"),
            "2027": study_pin("calendar_2027")}


def read_checked(path, digest):
    raw = path.read_bytes()
    assert hashlib.sha256(raw).hexdigest() == digest
    return raw


def rows(path, digest):
    blob = read_checked(path, digest)
    result = {}
    for r in csv.DictReader(blob.decode("utf-8-sig").splitlines()):
        d = r.pop("date")
        assert d not in result
        result[d] = r
    assert sorted(result) == list(result)
    return result


def interval(prev, stop):
    d = date.fromisoformat(prev) + timedelta(days=1)
    while d < date.fromisoformat(stop):
        yield d.isoformat()
        d += timedelta(days=1)


def compare(a, b, col, official):
    actual = Decimal(b[col]) / Decimal(a[col]) - 1
    assert abs(actual - Decimal(official[col])) < Decimal("2e-15")
    return 1


m = json.loads(read_checked(declaration / "manifest.json", panel_hash))
assert m["formal_eligible"] is m["label_inputs"] is False
tables = {k: rows(declaration / k, v) for k, v in m["sha256"].items()}
days = list(tables["clock.csv"])
assert len(days) == 726 and all(list(t) == days for t in tables.values())
levels = {}
for group in ("price", "bond"):
    root = data / "extra/v1" / group
    src = json.loads(read_checked(root / "manifest.json", m["sources"][group]["manifest_sha256"]))
    levels[group] = rows(root / "levels.csv", src["sha256"]["levels.csv"])
cases = []
for lag, prev, disclosure, current in (
        ("2023-12-28", "2023-12-29", "2023-12-31", "2024-01-02"),
        ("2024-06-27", "2024-06-28", "2024-06-30", "2024-07-01")):
    assert days[days.index(current)-2:days.index(current)] == [lag, prev]
    assert tables["clock.csv"][current]["prior_date"] == prev
    bond = tables["bond_clock.csv"][current]
    assert (bond["bond_from"], bond["bond_to"]) == (lag, prev)
    closed = list(interval(prev, current))
    assert disclosure in closed and date.fromisoformat(disclosure).weekday() == 6
    assert not set(closed).intersection(days)
    assert all(not set(closed).intersection(pts) for pts in levels.values())
    count = 0
    for col in m["sources"]["price"]["order"].split(","):
        for series in ("price8.csv", "price12.csv", "price12_lagBond1.csv"):
            count += compare(levels["price"][prev], levels["price"][current], col, tables[series][current])
    for col in m["sources"]["bond"]["order"].split(","):
        count += compare(levels["bond"][prev], levels["bond"][current], col, tables["price12.csv"][current])
        count += compare(levels["bond"][lag], levels["bond"][prev], col, tables["price12_lagBond1.csv"][current])
    cases.append(dict(day=current, previous=prev, bond_lag_start=lag, off_grid=disclosure,
                      closed=closed, comparisons=count, disclosure_as_factor=False, historical_only=True))
annual = {}
for year, pin in versions.items():
    doc = json.loads((reviewed / "calendar" / (year + ".json")).read_bytes())
    assert doc.pop("version") == pin == hashlib.sha256(json.dumps(
        doc, ensure_ascii=False, separators=(",", ":"), sort_keys=True).encode()).hexdigest()
    annual.update(doc["days"])
assert all(annual[x] for x in ("2026-12-30", "2026-12-31", "2027-01-04"))
closed = list(interval("2026-12-31", "2027-01-04"))
assert len(closed) == 3 and all(annual[x] is False for x in closed)
cases.append(dict(day="2027-01-04", previous="2026-12-31", bond_lag_start="2026-12-30",
                  closed=closed, disclosure_as_factor=False, schedule_only=True))
print(json.dumps(dict(schema="ml10.offgrid.qa.1", approved_preview=versions, frozen_sha256=panel_hash,
                      fund_nav_trade_or_model_results_read=False, cases=cases), sort_keys=True))
