"""Reconcile disclosed actions after the fact. Never alter the NAV or feed the signal."""
from __future__ import annotations

import argparse
import csv
import re
import tempfile
from decimal import Decimal
from pathlib import Path

from panel import check, day, read, sha, valid_codes


def number(text):
    value = Decimal(text)
    check(value.is_finite(), "non-finite numeric input")
    return value


def check_events(nav, events, identities):
    identity = {}
    for doc in identities:
        c = doc["code"]
        check(c not in identity, "multiple identity judgements for a code")
        pin = doc["version"]
        check(re.fullmatch("[a-f0-9]{64}", pin), "invalid source reference")
        identity[c] = (doc["body_code"] == c and doc["title_ok"] in ("True", "1"), pin)
    valid_codes(list(identity))
    event = {}
    for item in events:
        c = item["code"]
        key = c, day(item["date"])
        check(key not in event, "duplicate or combined action requires adjudication")
        check(c in identity and identity[c][1] == item["source_version"], "unpaired evidence")
        factor, cash = number(item["split"]), number(item["cash"])
        kind = item["action"]
        check((kind == "split" and factor > 0 and cash == 0) or
              (kind == "dividend" and factor == 1 and cash >= 0), "invalid event convention")
        event[key] = (kind, factor, cash)
    last = {}
    results = {}
    for item in nav:
        code = item["code"]
        check(code in identity, "missing identity review")
        current = day(item["date"])
        key = (code, current)
        prev_date, previous = last.get(code, ("", None))
        check(current > prev_date, "NAV rows must be ordered and unique within each code")
        net = number(item["nav"])
        check(net > 0, "non-positive NAV")
        last[code] = (current, net)
        hint = item["event"]
        check(hint in ("none", "dividend", "split", "unknown"), "unknown event encoding")
        if hint == "none" and key not in event:
            continue
        raw = web = None
        valid = identity[code][0]
        observed, factor, cash = event.pop(key, ("", None, None))
        if previous is not None and item["return_pct"]:
            growth = 1 + number(item["return_pct"]) / 100
            check(growth > 0, "invalid return")
            raw = abs(net / previous - growth) * 10000
            if observed:
                web = abs((net * factor + cash) / previous - growth) * 10000
        if not valid:
            reason = "identity_conflict"
        elif not observed:
            reason = "event_source_missing"
        elif observed != hint:
            reason = "event_type_conflict"
        elif web is None:
            reason = "no_prior_or_return"
        elif web > 1:
            reason = "factor_conflict"
        else:
            reason = "consistent"
        results[key] = (hint, observed, raw, web, reason)
    for key, (kind, _, _) in event.items():
        results[key] = ("", kind, None, None, "no_nav" if identity[key[0]][0] else "identity_conflict")
    for key in sorted(results):
        yield key + results[key]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("nav", "events", "identities", "output"):
        parser.add_argument(key, type=Path)
    args = parser.parse_args()
    dest = args.output
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        p = Path(tmp) / "checked.csv"
        with p.open("x", encoding="utf8", newline="") as fd:
            writer = csv.writer(fd, lineterminator="\n")
            writer.writerow("code date event action raw_bp event_bp reason".split())
            writer.writerows(check_events(read(args.nav), read(args.events), read(args.identities)))
        dest.hardlink_to(p)
    print(sha(dest.read_bytes()))


if __name__ == "__main__":
    main()
