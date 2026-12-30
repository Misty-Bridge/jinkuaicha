"""Run offline CLI integration with the accepted-for-QA exchange pins.

Only generated events are staged in a temporary directory. Use it after both
annual calendars' verification times. No release or approval is generated
outside the temporary tree. No wall clock override is used.
"""
if not __debug__:
    raise RuntimeError("verification requires assertions")
import hashlib
import json
from datetime import datetime, timedelta, timezone
from pathlib import Path
import sys
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from study_pin import study_pin
import subprocess
import tempfile
import time


def dump(j):
    return (json.dumps(j, separators=(",", ":"), sort_keys=True) + "\n").encode()


def sha(b):
    return hashlib.sha256(b).hexdigest()


def now():
    return time.time_ns() // 1000000


pins = {"2026": study_pin("calendar_2026"),
        "2027": study_pin("calendar_2027")}
build = Path(sys.argv[1]).resolve()
accepted = Path(sys.argv[2]).resolve()
loader = sys.argv[3:]
ids = ["sh000300", "sh000016", "sh000905", "sh000852", "sz399006", "sh000928", "sh000932", "sh000933",
       "sh000012:lag1", "sh000013:lag1", "sh000022:lag1", "sh000061:lag1"]
series = sha(b"fictional-universe-for-cli-tests")
tz = timezone(timedelta(hours=8))
start = now()
assert datetime.fromtimestamp(start/1000, tz).date().isoformat() >= "2026-12-30"
records = []
with tempfile.TemporaryDirectory(prefix="ml10-offline-only-") as temp:
    root = Path(temp)
    directory = root / "indices"
    (directory / "inbox").mkdir(parents=True)
    (root / "calendar").mkdir()
    (root / "selection").mkdir()
    for year, expected in pins.items():
        raw = (accepted / "calendar" / (year + ".json")).read_bytes()
        doc = json.loads(raw)
        assert doc.pop("version") == expected == sha(dump(doc).rstrip(b"\n"))
        assert doc["verified_ms"] <= start
        (root / "calendar" / (year + ".json")).write_bytes(raw)
    approval = {"schema": "cn.exchange.approval.v1", "versions": pins}
    (root / "calendar/approved.json").write_bytes(dump(approval))
    identity = {"scope": "forward", "series": series, "ids": ids}
    (root / "selection/identity.json").write_bytes(dump(identity))
    auth = {**identity, "schema": "ml10.grant.v1", "source": "synthetic_test",
            "approved_ms": start, "expires_ms": start + 172800000, "allow_internal": True,
            "allow_derived_display": True, "policy_sha256": sha(b"no-real-authorization")}
    (directory / "authorization.json").write_bytes(dump(auth))

    def run(*args, data=b"", exit_code=0):
        prog = "index-deliver" if data else "index-daily"
        t = now()
        r = subprocess.run([*loader, str(build / prog), *args], input=data, capture_output=True,
                           timeout=15, env={"TZ": "UTC"})
        assert r.returncode == exit_code, (r.returncode, r.stderr[:256], r.stdout[:256])
        obj = json.loads(r.stdout)
        records.append({"tool": prog, "status": obj["status"], "exit": r.returncode, "ms": now() - t})
        return obj

    def batch(sequence, day):
        at = int(datetime.strptime(day + "150000", "%Y%m%d%H%M%S").replace(tzinfo=tz).timestamp() * 1000)
        items = []
        for index, name in enumerate(ids):
            item = {"id": name.split(":")[0], "day": day, "basis": "bond" if index >= 8 else "price",
                    "currency": "CNY", "unit": "index_points", "level": str(2000 + index + sequence),
                    "evidence": "official_final", "source_ms": at, "first_visible_ms": at + 30000,
                    "received_ms": at + 32000, "validated_ms": at + 32001, "expires_ms": start + 172800000,
                    "raw_sha256": sha((day + name + "synthetic").encode())}
            item["version"] = sha(dump(item))
            items.append(item)
        return dump({"schema": "ml10.level.v1", "series": series, "source": auth["source"],
                     "sequence": sequence, "items": items})

    assert run("sync", root, exit_code=3)["status"] == "awaiting_source"
    # Explicit closed days and years lacking accepted calendars are separate
    # failures. One off-grid event must not advance any part of the batch.
    for day in ("20231231", "20240630", "20261227", "20270101", "20270102", "20270103"):
        mixed = json.loads(batch(1, "20261228"))
        mixed["items"][-1] = json.loads(batch(1, day))["items"][-1]
        blocked = run(root, data=dump(mixed), exit_code=3)
        assert blocked["status"] == ("calendar_unconfirmed" if day[:4] not in pins else "identity_or_basis")
        assert not (directory / "inbox/head.json").exists()
        assert not (directory / "inbox/1.json").exists()
        records[-1]["rejected_date"] = day
    pair = [batch(i + 1, d) for i, d in enumerate(("20261228", "20261229"))]
    assert run(root, data=pair[1], exit_code=3)["status"] == "sequence_gap"
    for i, raw in enumerate(pair, 1):
        r = run(root, data=raw)
        assert r["sequence"] == i and r["head"] == i and r["sha256"] == sha(raw)
        assert (directory / f"inbox/{i}.json").read_bytes() == raw
        assert run(root, data=raw)["replay"]
    assert run(root, data=pair[0])["head"] == 2
    assert run("sync", root)["changed"] == 24
    assert run("sync", root)["replay"]
    for i in (1, 2):
        receipt = json.loads((directory / f"private/journal/{i}.json").read_bytes())
        assert receipt["calendar_versions"] == {"2026": pins["2026"]}
        assert start <= receipt["observed"] <= receipt["checked"] <= now()
    # A full 252-day span at the end of 2026 also needs a verified 2025 tail.
    h = run("history", root, "20261229", exit_code=3)
    assert h["status"] == "calendar_unconfirmed" and not h["authorized"] and "rows" not in h
    assert json.loads((directory / "out/history.json").read_bytes()) == h
    b = run("prepare", root, "1505", exit_code=3)
    assert b["status"] in {"missing_level", "late", "closed", "calendar_unconfirmed"}
    assert not b["authorized"] and "indices" not in b
    assert json.loads((directory / "out/1505.json").read_bytes()) == b
    auth["allow_internal"] = False
    (directory / "authorization.json").write_bytes(dump(auth))
    assert run("sync", root, exit_code=3)["status"] == "authorization"
    assert run(root, data=pair[1], exit_code=3)["status"] == "authorization"
print(json.dumps({"scope": "qa_only", "synthetic_rows": 24, "years": pins, "calls": records}, sort_keys=True))
