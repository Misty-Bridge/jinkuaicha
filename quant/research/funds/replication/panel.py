"""Offline reconstruction of fund inputs. No index returns, model outputs or portfolio scores."""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import math
import re
import tempfile
from datetime import date, datetime, timedelta, timezone
from decimal import Decimal
from pathlib import Path

BJ = timezone(timedelta(hours=8))
FIELDS = ["open", "high", "low", "close", "volume", "amount"]


def check(ok, reason):
    if not ok:
        raise ValueError(reason)


def sha(raw):
    return hashlib.sha256(raw).hexdigest()


def day(text):
    check(date.fromisoformat(text).isoformat() == text, "date must be YYYY-MM-DD")
    return text


def read(path):
    with path.open(encoding="utf-8-sig", newline="") as handle:
        yield from csv.DictReader(handle)


def valid_codes(values):
    check(values and len(values) == len(set(values)), "empty or duplicated codes")
    check(all(re.fullmatch("[0-9]{6}", c) for c in values), "expected six-digit codes")


def series(folder, code):
    ref = (folder / "latest").read_text(encoding="ascii").strip()
    check(re.fullmatch("[a-f0-9]{64}", ref), "invalid source reference")
    raw = (folder / (ref + ".js")).read_bytes()
    check(sha(raw) == ref, "NAV source hash changed")
    text = raw.decode("utf-8")

    def value(name):
        marker = "var " + name + " = "
        check(text.count(marker) == 1, "ambiguous or absent NAV field")
        return json.loads(text.split(marker, 1)[1].split(";", 1)[0])

    check(value("fS_code") == code, "source identity mismatch")
    received = (folder / (ref + ".utc")).read_text(encoding="ascii").strip()
    check(datetime.fromisoformat(received.replace("Z", "+00:00")).tzinfo is not None, "missing time zone")
    data = value("Data_netWorthTrend")
    check(isinstance(data, list) and data, "empty response is not a historical NAV table")
    return data, ref, received


def nav(codes, raw, start, end, out, documented_missing=()):
    valid_codes(codes)
    missing = list(documented_missing)
    if missing:
        valid_codes(missing)
        check(set(missing) <= set(codes), "unexpected documented absence")
    check(day(start) <= day(end), "invalid window")
    writer = csv.writer(out, lineterminator="\n")
    writer.writerow("code,date,nav,return_pct,adjusted_nav,event,available_at,received_at,source_version,pit".split(","))
    for code in sorted(codes):
        if code in missing:
            check(not (raw / code / "latest").exists(), "documented absence conflicts with available NAV")
            continue
        data, ref, received = series(raw / code, code)
        previous = ""
        index = Decimal(1)
        for item in data:
            ms = item["x"]
            check(type(ms) is int and (ms + 28800000) % 86400000 == 0, "valuation day is not Beijing midnight")
            d = datetime.fromtimestamp(ms // 1000, BJ).date().isoformat()
            if not start <= d <= end:
                continue
            check(d > previous, "unordered or duplicated NAV date")
            net = Decimal(str(item["y"]))
            check(net.is_finite() and net > 0, "invalid NAV")
            note = item.get("unitMoney") or ""
            kind = "none" if not note else "dividend" if note.startswith("分红") else "split" if note.startswith("拆分") else "unknown"
            change = ""
            if previous:
                change = Decimal(str(item["equityReturn"]))
                check(change.is_finite() and change > -100, "invalid return")
                index *= 1 + change / 100
            writer.writerow([code, d, format(net, "f"), change, format(index, ".14g"),
                             kind, received, received, ref, 0])
            previous = d


def status(values):
    if not values:
        return "missing"
    o, h, low, close, volume, amount = [float(x) if x else math.nan for x in values]
    if volume == amount == 0:
        return "zero_range_conflict" if h > low else "reported_zero"
    if volume == 0 and amount > 0:
        return "contradiction"
    valid = all(math.isfinite(v) for v in (o, h, low, close, volume, amount))
    if not (valid and low > 0 and low <= close <= h and low <= o <= h and volume > 0 and amount > 0):
        return "invalid_or_incomplete"
    return "positive_volume" if volume * low - 1 <= amount <= volume * h + 1 else "amount_inconsistent"


def market(roster, sessions, inputs, out):
    valid_codes([row["code"] for row in roster])
    check(sessions and sorted(set(sessions)) == sessions, "unordered, duplicated or empty calendar")
    for d in sessions:
        day(d)
    writer = csv.writer(out, lineterminator="\n")
    writer.writerow(["code", "date"] + FIELDS + ["status", "suspension", "market", "board",
                                                 "received_at", "source_version", "pit"])
    for obj in roster:
        code, exchange, board = (obj[k] for k in ("code", "market", "board"))
        check(exchange in {"sh", "sz"} and board in {"ETF", "LOF"}, "market or board")
        symbol = exchange + code
        folder = inputs / symbol
        data = folder / "data.csv"
        received = ref = ""
        bars = {}
        if data.exists():
            evidence = json.loads((folder / "version.json").read_bytes())
            check(evidence["url"].endswith("/" + symbol + "/hisdata_klc2/klc_kl.js"), "price source identity")
            ref = sha((folder / "source").read_bytes())
            check(ref == evidence["hash"], "price source hash changed")
            normalized = evidence.get("normalized_sha256")
            if normalized is not None:
                check(normalized == sha(data.read_bytes()), "decoded price file changed")
            received = evidence["at"]
            previous = ""
            for record in read(data):
                d = day(record["date"])
                check(d > previous, "unordered or duplicated price date")
                previous = d
                bars[d] = [record[k] for k in FIELDS]
        for d in sessions:
            values = bars.get(d)
            state = status(values) if bars else "source_missing"
            if state == "positive_volume":
                check(re.fullmatch(r"\d+(\.\d+)?", values[3]), "invalid close format")
            writer.writerow([code, d, *(values or [""] * len(FIELDS)), state, "unknown",
                             exchange, board, received, ref, 0])


def execute(args):
    path = args.output
    check(not path.exists(), "choose a new output file")
    path.parent.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=path.parent) as stage:
        prepared = Path(stage) / "result.csv"
        with prepared.open("x", encoding="utf-8", newline="") as out:
            if args.command == "nav":
                exceptions = list(read(args.missing)) if args.missing else []
                check(all(row["reason"].strip() for row in exceptions), "each missing source needs a reason")
                nav(args.codes.read_text(encoding="ascii").split(), args.raw, args.start, args.end, out,
                    [row["code"] for row in exceptions])
            else:
                market(list(read(args.roster)), [r["date"] for r in read(args.calendar)], args.inputs, out)
        # A hard link is an atomic, no-replace publication on the same filesystem.
        path.hardlink_to(prepared)
    print(sha(path.read_bytes()))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    command = p.add_subparsers(dest="command", required=True)
    for name, inputs in [("nav", ["codes", "raw", "start", "end"]), ("market", ["roster", "calendar", "inputs"])]:
        c = command.add_parser(name)
        if name == "nav":
            c.add_argument("--missing", type=Path, help="pre-declared code,reason CSV for unavailable sources only")
        for key in inputs + ["output"]:
            c.add_argument(key, type=str if key in ("start", "end") else Path)
    execute(p.parse_args())


if __name__ == "__main__":
    main()
