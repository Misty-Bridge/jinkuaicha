"""Offline recovery test. No direct access to providers or production roots."""
from argparse import ArgumentParser
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time

parser = ArgumentParser()
parser.add_argument("state", type=Path)
parser.add_argument("pin")
parser.add_argument("work", type=Path)
parser.add_argument("cmd", nargs="+")
args = parser.parse_args()
root = args.state.resolve()
tests = []


def must(condition, title):
    if not condition:
        raise AssertionError(title)
    tests.append(title)


def obj(path):
    return json.loads(path.read_text(encoding="utf-8"))


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


@contextmanager
def corrupted(path):
    before = path.read_bytes()
    try:
        doc = json.loads(before)
        doc["hash"] = "c" * 64
        path.write_text(json.dumps(doc), encoding="utf-8")
        yield
    finally:
        path.write_bytes(before)


def call(state, stage, success, case, pin=args.pin):
    result = subprocess.run([*args.cmd, stage, state, pin],
                            capture_output=True, timeout=90, check=False)
    if success:
        must(result.returncode == 0, case)
        return json.loads(result.stdout)
    must(result.returncode == 1 and not result.stdout and
         b"refused" in result.stderr, case)
    return None


def fits(folder):
    return list(folder.glob("candidates/*/*/fits/*.json"))


def reject_changed(state, path, name):
    with corrupted(path):
        call(state, "verify", False, name)


reference = call(root, "verify", True, "independent review of source state")
day = obj(root / "sealed.json")
ref = obj(root / "review.json")
pure = obj(root / "weights-only.json")
must(day["hash"] == args.pin, "external input pin")
must(not any(pure[x] for x in ("publication_grant", "published", "formal_eligible",
                               "first_seen_labels")), "internal only")
must(pure["calendar_approval"] == "private_local_only" and pure["calendar_approved_ms"] <= day["began_ms"] and
     pure["calendar_approval_sha256"] == day["calendar_approval_sha256"],
     "calendar signed before input read")
must(day["validated_ms"] <= ref["training_ms"] <= ref["sealed_ms"]
     <= time.time_ns() // 1_000_000, "ordered actual times")
must(day["target_week"] == "20270104", "no current week retroactivity")
must(all(set(f) == {"n", "status", "version", "weights"} for f in pure["funds"].values()),
     "weights-only allowlist")
must(len(pure["funds"]) == 200 and all(126 <= f["n"] <= 252 and
     len(f["weights"]) == 12 and abs(sum(f["weights"]) - 1) < 1e-7
     for f in pure["funds"].values()), "real 200 x 12 simplex")
must(day["panel"]["gaps"]["20261229"]["missing_returns"] == ["sz399006"],
     "missing final price factor blocks full date")
must(day["panel"]["gaps"]["20261229"]["lag"] == "20261228", "previous trading day")
must(day["panel"]["sessions_including_lags"] == {"2025": 12, "2026": 242},
     "252 with two prior exchange endpoints")
must(len(day["source"]["receipts"]) == 12 and
     sum(s["received_ms"] is None for s in day["source"]["receipts"].values()) == 2,
     "no invented arrival times")
must(all(s["validated_ms"] <= day["validated_ms"] and
     (s["received_ms"] is None or s["received_ms"] <= s["validated_ms"])
     for s in day["source"]["receipts"].values()), "source timestamp order")

with tempfile.TemporaryDirectory(dir=args.work, prefix="restore-") as tmp:
    out = Path(tmp)
    for name in ("sealed.json", "baseline.json", "identity.json"):
        shutil.copy2(root / name, out / name)
    shutil.copytree(root / "baseline", out / "baseline")
    must(not fits(out), "empty recovery destination")
    call(out, "verify", False, "incomplete state has no commit")
    call(out, "fit", False, "wrong pinned input refused", "d" * 64)
    fd = os.open(out, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        call(out, "fit", False, "concurrent writer refused")
    finally:
        os.close(fd)
    with corrupted(out / "sealed.json"):
        call(out, "fit", False, "corrupt sealed input refused before training")
    with corrupted(next((out / "baseline").glob("*.json"))):
        call(out, "fit", False, "swapped fund refused before training")
    with corrupted(out / "identity.json"):
        call(out, "fit", False, "corrupt identity refused before training")
    must(not fits(out), "all input failures before any fit")
    proc = subprocess.Popen([*args.cmd, "fit", out, args.pin],
                            stderr=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 45
        while proc.poll() is None and len(fits(out)) < 10 and time.monotonic() < deadline:
            time.sleep(0.001)
        proc.kill()
    finally:
        proc.communicate(timeout=10)
    partial = len(fits(out))
    must(proc.returncode < 0 and 10 <= partial < 200, "interrupted after multiple fund writes")
    must(not any(out.glob("candidates/*/*/manifest.json"))
         and not (out / "weights-only.json").exists() and not (out / "review.json").exists(),
         "interrupted run is not visible")
    call(out, "verify", False, "no projection of partial fit")
    recovered = call(out, "fit", True, "recover without original archives")
    must(recovered["candidate"] == reference["candidate"], "same input identity")
    previous = obj(next(root.glob("candidates/*/*/manifest.json")))
    after = obj(next(out.glob("candidates/*/*/manifest.json")))
    must(after["parts"] == previous["parts"] and len(after["parts"]) == 200,
         "200 identical model outputs")
    must(after["sealed_ms"] > previous["sealed_ms"], "new actual receipt, no backdating")
    must(obj(out / "weights-only.json")["funds"] == pure["funds"], "200 identical weight rows")
    committed = {p.relative_to(out): digest(p) for p in out.rglob("*.json")}
    must(call(out, "fit", True, "rerun completed state") == recovered, "rerun is idempotent")
    must(call(out, "verify", True, "reverify completed state") == recovered, "verification agrees")
    must(committed == {p.relative_to(out): digest(p) for p in out.rglob("*.json")},
         "no files changed on idempotent rerun")
    for path in [out / "weights-only.json", out / "review.json",
                 next(out.glob("candidates/*/*/manifest.json")), fits(out)[0]]:
        reject_changed(out, path, "damaged " + ("fit" if path.parent.name == "fits" else path.name))
    (out / "review.json").unlink()
    call(out, "verify", False, "commit absent after final model write")
    must(call(out, "fit", True, "commit rebuilt") == recovered, "rebuild preserves original receipt")
    must(not (out / "released").exists() and not (out / "public").exists(), "no publication path")
print(json.dumps({"passed": len(tests), "tests": tests, "input": args.pin, "candidate": reference["candidate"],
                  "partial_before_interrupt": partial, "ready_before": previous["sealed_ms"],
                  "ready_after": after["sealed_ms"], "identical_fits": len(after["parts"]),
                  "not_published": True}, indent=2))
