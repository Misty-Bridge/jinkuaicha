#!/usr/bin/env python3
"""Read one signed worker release's --plan JSON from stdin. No wall clock or DB access."""
from datetime import datetime, timedelta
import json
import re
import sys

KINDS = frozenset("scan info holdings nav maintenance roster realtime estimate "
                  "save_estimate history zero adjusted archive".split())


def require(condition):
    if not condition:
        raise ValueError("plan")


def unique(pairs):
    result = dict(pairs)
    require(len(result) == len(pairs))
    return result


def timestamp(text):
    require(isinstance(text, str) and re.fullmatch(r"\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d\+08:00", text))
    return datetime.fromisoformat(text)


def summarize(document, pivot):
    require(set(document) == {"day", "calendar", "planned"})
    day = pivot.date().isoformat()
    require(document["day"] == day)
    cal = document["calendar"]
    require(type(cal["trading"]) is bool and type(cal["calendar_missing"]) is int and cal["calendar_missing"] == 0)
    require(cal["partition_ok"] is True and (pivot.month < 12 or cal["next_year_ok"] is True))
    jobs = document["planned"]
    require(type(jobs) is list and 1 <= len(jobs) <= 1024)
    slots = set()
    expired = []
    pending = []
    later = []
    older_possible = []
    archive = []
    midnight = pivot.replace(hour=0, minute=0, second=0, microsecond=0)
    for job in jobs:
        require(set(job) == {"kind", "slot", "due_at", "deadline", "budget"})
        kind, slot = job["kind"], job["slot"]
        require(kind in KINDS and type(slot) is int and 0 <= slot < 86400)
        require(type(job["budget"]) is int and 0 < job["budget"] <= 12)
        due = timestamp(job["due_at"])
        end = timestamp(job["deadline"])
        require(midnight <= due < end <= midnight + timedelta(days=8))
        require((kind, slot) not in slots)
        slots.add((kind, slot))
        if kind == "archive":
            require(due.date() == pivot.date() + timedelta(days=1))
            archive.append(job["due_at"])
        else:
            require(due.date() == pivot.date() and end <= midnight + timedelta(days=1))
            if kind not in {"roster", "zero", "adjusted"} and midnight + timedelta(seconds=slot) <= pivot < end:
                older_possible.append({"kind":kind,"slot":slot})
            if end <= pivot:
                expired.append(job)
            elif due <= pivot:
                pending.append(job)
            else:
                later.append(job)
    require(len(archive) == int(cal["trading"]))
    require(any(j["kind"] == "nav" for j in jobs))
    pending.sort(key=lambda j: (j["due_at"], j["kind"]))
    later.sort(key=lambda j: (j["due_at"], j["kind"]))
    return {
        "at": pivot.isoformat(), "trading": cal["trading"], "calendar_checked": True,
        "expired": len(expired), "future": len(later), "review_count": len(pending),
        "already_due_but_unexpired": [{"kind": j["kind"], "slot": j["slot"],
            "due_at": j["due_at"], "deadline": j["deadline"]} for j in pending],
        "legacy_by_nominal_slot": sorted(older_possible, key=lambda j: (j["slot"], j["kind"])),
        "next_due": later[0]["due_at"] if later else None, "archive_disabled": True,
        "theoretical_archive_due": archive,
    }


if __name__ == "__main__":
    try:
        require(len(sys.argv) == 2)
        data = sys.stdin.buffer.read(262145)
        require(0 < len(data) <= 262144)
        out = summarize(json.loads(data, object_pairs_hook=unique), timestamp(sys.argv[1]))
        print(json.dumps(out, separators=(",", ":")))
    except (ValueError, TypeError, KeyError, OverflowError, RecursionError):
        raise SystemExit("market_plan_rejected")
