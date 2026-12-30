"""Run an entirely artificial panel. No market data, supplied paths to feeds or network client."""
from argparse import ArgumentParser
from collections import defaultdict
from datetime import date, timedelta
from decimal import Decimal
from pathlib import Path
from tempfile import TemporaryDirectory
import csv
import subprocess

from fixture21 import save, synth
from prepare_a import require, sha
from prepare_d import CASES, CHECKS, IDENTITY, LABELS, NON, prepare, signature


def read(path):
    with path.open(encoding="ascii", newline="") as stream:
        return list(csv.DictReader(stream))


def unpack(d):
    return date(int(d[:4]), int(d[4:6]), int(d[6:]))


def create_labels(root):
    directory = root / "supply_labels"
    directory.mkdir()
    values = read(root / "labels" / "targets.csv")
    dates = sorted({unpack(r["date"]) for r in values})
    names = sorted({r["code"] for r in values})
    index = {v: i for i, v in enumerate(dates)}
    identity = [(c, int(i != 3), int(i != 12), 0, 0, 0) for i, c in enumerate(names)]
    targets, events = [], []
    for r in values:
        day, c = unpack(r["date"]), r["code"]
        i = index[day]
        j = names.index(c)
        observed = r["status"] == "ok"
        tag = "none" if observed else ""
        if i and observed and (i + j * 3) % 31 == 5:
            tag = "dividend"
            events.append((c, day, dates[i-1], 1, 1, tag, "", "no_external_entry"))
        elif i and observed and (i + j * 7) % 23 == 7:
            events.append((c, day, dates[i-1], 1, 1, tag, "", "unexplained_return_over_one_bp"))
        targets.append((c, day, r["nav"], tag, int(observed), 0, 0))
    gap = next(day - timedelta(days=1) for day in dates[1:] if day - timedelta(days=1) not in dates)
    save(directory / "labels.csv", LABELS, sorted(targets))
    save(directory / "identity.csv", IDENTITY, identity)
    save(directory / "non_sessions.csv", NON, [(names[0], gap, "1.02", "unknown")])
    save(directory / "events.csv", CHECKS, sorted(events))
    prepare(directory, signature(directory), root / "cases", dates[0].isoformat(),
            dates[-1].isoformat(), len(names), len(dates))
    return len(dates), (dates[-1] + timedelta(days=2)).strftime("%Y%m%d")


def check_panel(root, counts):
    """Check signs, price independence and the fixed-quota decisions using the standard library."""
    key = lambda row: (row["date"], row["code"])
    decisions = {key(r): r for r in read(root / "C" / "choices.csv")}
    require(len(decisions) == 20 * counts, "decision grid")
    require(any(r["eligibility"] == "at_par" for r in decisions.values()), "parity case")
    ranks = read(root / "C" / "ranks.csv")
    grouping = defaultdict(list)
    for r in ranks:
        j = key(r)
        rec = decisions[j]
        grouping[r["scope"], j[0], rec["board"]].append((r, rec))
    require(len(grouping) == 4 * counts, "board and cohort calendar")
    for panel in grouping.values():
        good = [(k, s) for k, s in panel if s["eligibility"] == "eligible"]
        n = len(good)
        quota = sum(float(s["z"]) > 2 for k, s in good) if n >= 5 else 0
        require(all((int(k["n"]), int(k["k"]), int(k["k20"])) == (n, quota, n//5)
                    for k, s in panel), "common support")
        for method in ("z", "t", "w", "g", "s0", "prior"):
            score = "prior_blend" if method == "prior" else method
            direction = -1 if method in ("z", "s0") else 1
            ordered = sorted(good, key=lambda pair: (direction*float(pair[1][score]), pair[0]["code"]))
            require(all(int(pair[0]["rank_"+method]) == i for i, pair in enumerate(ordered, 1)), "rank")
    checked, available = [], []
    for case in CASES:
        panel = root / case
        truth = read(panel / "D-dir" / "truth.csv")
        estimates = read(panel / "D-nav" / "brier.csv")
        require(len(truth) == len(estimates) == len(decisions), "incomplete settlement")
        raw = {key(t): t for t in read(root / "cases" / case / "targets.csv")}
        ok, projected = set(), set()
        for row, brier in zip(truth, estimates):
            j = key(row)
            pred = decisions[j]
            require(j == key(brier) and row["label"] == brier["label"], "label mismatch")
            valid = row["label"] == "ok" and pred["eligibility"] == "eligible"
            require(int(row["verified"]) == valid, "wrong denominator")
            if valid:
                p, nav = Decimal(pred["price"]), Decimal(raw[j]["nav"])
                direction = int(p > nav) - int(p < nav)
                require(int(row["true_sign"]) == direction and
                        int(row["loss"]) == (direction != int(pred["sign"])), "sign mismatch")
                ok.add(j)
            else:
                require(row["loss"] == row["true_sign"] == "", "missing is not zero")
            if brier["observed"] == "1":
                require(all(0 <= float(brier[k]) <= 1 for k in ("forest", "global", "empirical")), "Brier domain")
                projected.add(j)
        require(any(decisions[j]["quote"] != "positive_volume" for j in projected), "price-free forecast")
        checked.append(ok)
        available.append(projected)
    for masks in (checked, available):
        require(masks[3] == masks[1] & masks[2] and masks[1] < masks[0] and masks[2] < masks[0], "mask logic")
    print("Synthetic matched directions:", [len(s) for s in checked])
    print("Synthetic price-free targets:", [len(s) for s in available])


def exercise(c, d, root, statistics=False, all_masks=False):
    synth(root)
    a = root / "A"
    b = root / "B"
    output = root / "C"
    market = root / "market"
    subprocess.run([c, a, b, market/"members.csv", market/"quotes.csv", output], check=True)
    names = ("choices.csv", "ranks.csv")
    before = [sha(output / f) for f in names]
    days, cutoff = create_labels(root)
    for case in CASES:
        (root / case).mkdir()
        subprocess.run([d, "D-nav", a, b, root/"cases"/case, root/case/"D-nav", cutoff], check=True)
    for case in CASES:
        subprocess.run([d, "D-dir", output, root/"cases"/case, root/case/"D-dir", cutoff], check=True)
    check_panel(root, days)
    if statistics or all_masks:
        import verify_c, verify_d, summary21, verify_report, audit_masks
        verify_c.verify(a, b, output)
        (root / "reports").mkdir()
        for case in CASES if all_masks else CASES[:1]:
            nav, truth = root / case / "D-nav", root / case / "D-dir"
            report = root / "reports" / case
            verify_d.nav(a, b, root/"cases"/case, nav)
            verify_d.direction(output, root/"cases"/case, truth)
            summary21.run(output, nav, truth, report, days)
            verify_report.verify(output, truth, report)
        if all_masks:
            audit_masks.reconcile(root, root / "reports")
    require(before == [sha(output / f) for f in names], "selection changed")
    print("Synthetic panel completed. No historical inference.")


if __name__ == "__main__":
    parser = ArgumentParser(description=__doc__)
    parser.add_argument("c", type=Path, help="audit_c executable")
    parser.add_argument("d", type=Path, help="audit_d executable")
    parser.add_argument("--statistics", action="store_true", help="check all statistics on the main synthetic mask")
    parser.add_argument("--all-masks", action="store_true", help="repeat the statistical checks on all synthetic masks")
    parser.add_argument("--keep", type=Path, help="write to a new non-existent directory")
    args = parser.parse_args()
    c, d = args.c.resolve(strict=True), args.d.resolve(strict=True)
    if args.keep is None:
        with TemporaryDirectory() as tmp:
            exercise(c, d, Path(tmp) / "artificial", args.statistics, args.all_masks)
    else:
        require(not args.keep.exists(), "fresh location required")
        exercise(c, d, args.keep, args.statistics, args.all_masks)
