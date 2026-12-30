"""Deterministic listed-share ranking and transfer cohorts. No daily market or label input."""
from __future__ import annotations

import argparse
import csv
import os
import tempfile
from decimal import Decimal
from pathlib import Path

from panel import check, day, read, sha, valid_codes


def rank(rows, asof):
    day(asof)
    valid_codes([row["code"] for row in rows])
    result = []
    for row in rows:
        check(row["board"] in {"ETF", "LOF"} and row["date"] == asof, "mixed snapshot")
        check(row["unit"] == "shares" and row["scope"] == "listed_shares", "incompatible shares")
        n, u = row["nav"], row["shares"]
        reason = row["reason"]
        if n and u and reason in ("", "recovered"):
            price, units = Decimal(n), Decimal(u)
            check(price.is_finite() and units.is_finite() and price > 0 and units > 0, "non-positive input")
            check(units == units.to_integral_value(), "listed shares must be integral")
            amount = price * units
        else:
            check(reason, "missing price or shares requires an explicit reason")
            amount = None
        result.append({"board": row["board"], "code": row["code"], "listed_cny": amount, "reason": reason})
    result.sort(key=lambda r: (r["board"], r["listed_cny"] is None, -(r["listed_cny"] or 0), r["code"]))
    counts = {"ETF": 0, "LOF": 0}
    for row in result:
        if row["listed_cny"] is None:
            row["size_rank"] = None
        else:
            counts[row["board"]] += 1
            row["size_rank"] = counts[row["board"]]
    return result


def split(ranked, prior, overlap, limit):
    valid_codes(prior)
    for values in overlap:
        valid_codes(values)
    check(limit > 0, "non-positive cutoff")
    reserved = set(prior)
    used = reserved.union(*overlap)
    unranked = set()
    previous = set()
    one, two = [], []
    for x in ranked:
        c = x["code"]
        if x["size_rank"] is None:
            unranked.add(c)
        elif x["size_rank"] <= limit:
            continue
        elif c in reserved:
            previous.add(c)
        else:
            one.append(c)
            if c not in used:
                two.append(c)
    return one, two, unranked, previous


def command():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("snapshot", type=Path)
    parser.add_argument("asof")
    parser.add_argument("prior", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--overlap", type=Path, action="append", default=[])
    parser.add_argument("--limit", type=int, default=100)
    args = parser.parse_args()
    ranked = rank(list(read(args.snapshot)), args.asof)
    codes = lambda f: f.read_text(encoding="ascii").split()
    one, two, absent, previous = split(ranked, codes(args.prior), [codes(p) for p in args.overlap], args.limit)
    check(not args.destination.exists(), "choose a new output directory")
    args.destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.destination.parent) as tmp:
        stage = Path(tmp) / "cohort"
        stage.mkdir()
        with (stage / "rank.csv").open("x", newline="", encoding="utf8") as fd:
            w = csv.DictWriter(fd, fieldnames=list(ranked[0]), lineterminator="\n")
            w.writeheader()
            w.writerows(ranked)
        for label, group in (("tail", one), ("transfer", two), ("unranked", sorted(absent)), ("already_used", sorted(previous))):
            raw = "".join(c + "\n" for c in group).encode("ascii")
            (stage / (label + ".txt")).write_bytes(raw)
            print(label, len(group), sha(raw))
        os.rename(stage, args.destination)


if __name__ == "__main__":
    command()
