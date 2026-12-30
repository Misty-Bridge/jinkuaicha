"""Offline QA only. Execute the local C++ readers and compare every matrix.
Usage: python3 rebuild.py DATA BUILD CHECK FRESH_NAME [ELF_LOADER --library-path LIBRARIES].
No collectors are run. Output stays under DATA/qa/FRESH_NAME.
"""
from pathlib import Path
import hashlib
import json
import os
import subprocess
import sys

if len(sys.argv) < 5 or not __debug__:
    raise SystemExit(__doc__)
data, build, check = (Path(s).resolve(strict=True) for s in sys.argv[1:4])
name = sys.argv[4]
if not name.replace("-", "").isalnum():
    raise ValueError("invalid QA directory")
new = data / "qa" / name
if new.parent.is_symlink():
    raise ValueError("unsafe QA directory")
new.mkdir(parents=True, exist_ok=False)
src = Path(__file__).resolve().parents[1]
runner = sys.argv[5:]
digest = lambda p: hashlib.sha256(p.read_bytes()).hexdigest()

def run(binary, *args, cwd=new, out=None, err=None):
    proc = subprocess.run([*runner, binary, *args], cwd=cwd, stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, timeout=120, check=False)
    if out:
        out.write_bytes(proc.stdout)
    else:
        print(proc.stdout.decode("utf-8").strip(), flush=True)
    if err:
        err.write_bytes(proc.stderr)
    else:
        print(proc.stderr.decode("utf-8").strip(), file=sys.stderr)
    proc.check_returncode()

source_count = 0
for line in (data / "full" / "manifest.sha256").read_text().splitlines():
    expected, path = line.split()
    assert digest(data / path) == expected, path
    source_count += 1

# Use a read-only input link layout in a new folder. Only create new outputs.
full = new / "full"
full.mkdir()
(full / "raw").symlink_to(os.path.relpath(data / "raw", full), target_is_directory=True)
run(build / "matrix", src / "pool.txt", cwd=full, err=full / "reject.log")
run(build / "window", "2026-12-25", "252", cwd=full, out=full / "groups.csv")
def rejected(root):
    return sorted(row.split(" rejected ")[0] for row in (root / "reject.log").read_text().splitlines())
assert rejected(full) == rejected(data / "full")
run(build / "index_issuer", "assemble", data / "extra", new / "extra")
(new / "commodity").mkdir()
run(build / "index_shfe", "assemble", data / "commodity", full / "levels.csv", new / "commodity" / "v1")
run(build / "index_align", new, new / "alignment")
run(check / "index_freeze", new / "extra", new / "early")
run(check / "index_lag_bonds", data / "early-v3", new / "lag")
run(check / "index_clock_case")
run(check / "index_gate_case")

report = {"source_checks": source_count, "rejected": len(rejected(full)), "matched": {}, "manifests": 0}
for newdir, origdir in [
    ("full", "full"), ("commodity/v1", "commodity/v1"), ("extra/price", "extra/v1/price"),
    ("extra/total", "extra/v1/total"), ("extra/bond", "extra/v1/bond"),
    ("alignment", "alignment-v1"), ("early", "early-v3"), ("lag", "early-v3-lagBond1"),
]:
    copy, original = new / newdir, data / origdir
    names = sorted(f.name for f in original.glob("*.csv"))
    assert names and names == sorted(f.name for f in copy.glob("*.csv"))
    for f in names:
        assert digest(copy / f) == digest(original / f), f"{newdir}/{f}"
        report["matched"][f"{newdir}/{f}"] = digest(copy / f)
    if newdir == "full":
        continue
    a, b = [json.loads((folder / "manifest.json").read_bytes()) for folder in [copy, original]]
    if newdir in {"early", "lag"}:
        for record, folder in [(a, copy), (b, original)]:
            assert (folder / "manifest.sha256").read_text().split()[0] == digest(folder / "manifest.json")
            del record["freeze_ms"], record["freeze_bj"]
    assert a == b, newdir
    report["manifests"] += 1
(new / "result.json").write_text(json.dumps(report, sort_keys=True, indent=2) + "\n", encoding="utf8")
print("PASS", source_count, "source checks,", len(report["matched"]), "matched CSVs,",
      report["manifests"], "matched manifests modulo freeze times")
