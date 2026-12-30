"""Offline QA of the first observed H.10 release, including the failed request.

Usage: python -X utf8 verify_h10.py RESEARCH_ROOT
No network, time substitution in the operational reader or fund inputs.
"""
if not __debug__:
    raise RuntimeError("verification requires assertions")
import csv
import hashlib
import json
import sys
from decimal import Decimal, getcontext
from pathlib import Path

getcontext().prec = 45
base = Path(sys.argv[1])
fx = base / "c5-reference/indices/fx"


def sha(file):
    return hashlib.sha256(file.read_bytes()).hexdigest()


def read(file):
    return json.loads(file.read_bytes(), parse_float=Decimal)


a = read(fx / "journal/1.json")
b = read(fx / "journal/2.json")
assert a["status"] == "fetch_failed" and a["http_status"] == 0 and "good" not in a
assert b["previous"] == hashlib.sha256(
    json.dumps(a, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
assert b["status"] == "ready" and b["http_status"] == 200 and b["transport_code"] == 0
assert a["next_ms"] == a["attempt_ms"] + 900000 <= b["started_ms"]
assert b["next_ms"] == b["attempt_ms"] + 86400000
assert b["started_ms"] < b["received_ms"] <= b["good"]["validated_ms"] <= b["attempt_ms"]
receipt = base / "qa/h10-attempt2.json"
assert receipt.read_bytes() == (base / "qa/h10-read2.json").read_bytes()
doc = read(receipt)
assert doc["status"] == "ready" and doc["sequence"] == 2
assert doc["formal_eligible"] is doc["allow_derived_display"] is doc["intraday"] is False
assert doc["first_visible_ms"] is None
assert doc["released_on_ny"] == "2026-12-28"
assert doc["received_ms"] == b["received_ms"] and b["good"]["version"] == doc["version"]
digest = doc["input_sha256"]
assert sha(fx / "raw" / (digest + ".html")) == b["input_sha256"] == digest
rates = doc["series"]
with (base / "full/external.csv").open(encoding="utf-8-sig", newline="") as f:
    external = {r["date"]: (r["DEXCHUS"], r["DEXHKUS"]) for r in csv.DictReader(f)
                if "2026-12-21" <= r["date"] <= "2026-12-25"}
assert len(external) == 5 and list(external) == [r["date"] for r in rates["fixings"]]
good, diffs = {}, []
for r in rates["fixings"]:
    leg1, leg2 = external[r["date"]]
    if not leg1 or not leg2:
        assert leg1 == leg2 == "" and r["status"] == "ND"
        assert r["cny_per_usd"] is r["hkd_per_usd"] is r["cny_per_hkd"] is None
        continue
    assert r["status"] == "ok" and (leg1, leg2) == (r["cny_per_usd"], r["hkd_per_usd"])
    cny = Decimal(leg1)
    hkd = cny / Decimal(leg2)
    good[r["date"]] = (cny, hkd)
    diffs.append(abs(hkd - r["cny_per_hkd"]))
assert len(good) == 4
start, stop = list(good)[-2:]
assert [start, stop] == [rates["from"], rates["to"]]
for k, kind in enumerate(("usd_cny_change", "hkd_cny_change")):
    diffs.append(abs(good[stop][k] / good[start][k] - 1 - rates[kind]))
assert max(diffs) < Decimal("2e-15")
print(json.dumps({"source_hash": digest, "receipt_hash": sha(receipt),
                  "matched_legs": 2 * len(good), "matched_ND": 5 - len(good),
                  "independent_origins": False, "max_decimal_error": str(max(diffs)),
                  "elapsed_ms": b["attempt_ms"] - b["started_ms"],
                  "backoff_ms": b["started_ms"] - a["attempt_ms"],
                  "first_visible_verified": False, "formal_eligible": False}, sort_keys=True))
