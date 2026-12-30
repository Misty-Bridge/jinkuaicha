"""Compare two independently authorized local archive week runs.

This utility only reads the sealed reports, model outputs and weights. It does
not read input NAV values or prices. No model or identifiers are exported.
"""
import argparse
import hashlib
import json
from pathlib import Path


def read(path):
    return json.loads(path.read_bytes())


def evidence(root):
    review = read(root / "review.json")
    weights = read(root / "weights-only.json")
    assert review["published"] is False and review["formal_eligible"] is False
    assert weights["published"] is False and weights["formal_eligible"] is False
    assert weights["input_sha256"] == review["input_sha256"]
    assert weights["candidate"] == review["candidate"]
    assert weights["hash"] == review["weights_sha256"]
    assert weights["target_week"] == review["target_week"]
    base = root / "candidates" / review["target_week"] / review["candidate"]
    index = read(base / "manifest.json")
    assert index["hash"] == review["manifest_sha256"]
    assert index["scope"] == "local" and review["scope"] == "internal_research"
    assert index["parts"].keys() == weights["funds"].keys()
    assert index["max_day"] == review["last_features_day"]
    if "window_end" in index:
        assert index["window_end"] == review["panel"]["range_end"]
        assert index["missing_tail_sessions"] == sum(
            date > index["max_day"] for date in review["panel"]["gaps"])
    per_fund = {}
    for code, proof in index["parts"].items():
        assert len(code) == 6 and code.isdigit()
        row = read(base / "fits" / (code + ".json"))
        export = weights["funds"][code]
        assert row["code"] == code and row["hash"] == proof
        assert row["days"] == export["n"] and row["status"] == export["status"] == "ok"
        assert row["version"] == export["version"] and row["cls"] == export["weights"]
        assert row["id"] == index["id"]
        per_fund[code] = {k: row[k] for k in (
            "status", "days", "unpaired", "from", "to", "cls", "rmse_bp",
            "inner", "outer")}
        if "r2" in row:
            per_fund[code]["r2"] = row["r2"]
    assert per_fund
    summary = {k: review[k] for k in (
        "ids", "target_week", "last_features_day", "panel", "calendar_check",
        "grid", "fund_review", "stats", "frozen_returns_checked")}
    return per_fund, summary, review


def main():
    if not __debug__:
        raise SystemExit("Run without -O: verification requires assertions")
    parser = argparse.ArgumentParser()
    parser.add_argument("reference", type=Path)
    parser.add_argument("rebuilt", type=Path)
    a = parser.parse_args()
    data, summary, m = evidence(a.reference)
    new, new_summary, other = evidence(a.rebuilt)
    assert summary == new_summary and data.keys() == new.keys()
    same = sum(row == new[k] for k, row in data.items())
    raw = json.dumps(data, sort_keys=True, separators=(",", ":"), allow_nan=False)
    result = {"funds":len(data), "same_numbers":same,
              "same_rule":m["rule"] == other["rule"],
              "same_candidate":m["candidate"] == other["candidate"],
              "assessment_sha256":hashlib.sha256(raw.encode()).hexdigest(),
              "n_weights":sum(len(x["cls"]) for x in data.values()),
              "n_outer_vectors":sum(len(x["outer"]) for x in data.values()),
              "not_published":True}
    print(json.dumps(result, sort_keys=True))
    assert same == len(data), "different numerical output"


if __name__ == "__main__":
    main()
