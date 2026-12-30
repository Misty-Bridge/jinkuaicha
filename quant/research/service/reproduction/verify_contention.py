"""Compare an isolated C5 paper worker with a concurrent paper worker on one core.

No external services, real inputs, persistent processes or running app are used.
Requires the non-installable C5_SCOPE=paper target on Linux.
"""
import argparse
from contextlib import ExitStack
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time


def run(worker, root, count, core):
    base = ["taskset", "-c", str(core)]
    if "TEST_LOADER" in os.environ:
        base += [os.environ["TEST_LOADER"], "--library-path", os.environ["TEST_LIBS"]]
    base += [worker, "volume"]
    dest = [root / f"case-{count}-{i}" for i in range(count)]
    for directory in dest:
        directory.mkdir()
    started = time.monotonic()
    with ExitStack() as cleanup:
        jobs = []
        for directory in dest:
            job = subprocess.Popen([*base, directory], stdin=subprocess.DEVNULL,
                                   stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                   text=True)
            jobs.append(job)
            cleanup.enter_context(job)
            cleanup.callback(job.kill)
        reports = []
        for job in jobs:
            stdout, _ = job.communicate(timeout=180)
            assert job.returncode == 0, "paper worker rejected the synthetic fixture"
            rows = [json.loads(row) for row in stdout.splitlines()]
            end = rows.pop()
            assert end["funds"] == 200 and end["checks"] >= 408
            stages = {r["stage"]: r for r in rows}
            assert len(stages) == 6
            peak = max(x["rss_high_kib"] for x in rows)
            assert 0 < peak <= 128 * 1024
            reports.append({"peak_kib": peak, "stages": rows,
                            "under_5s": stages["decide_200"]["wall_ms"] < 5000,
                            "under_30s": stages["prepare_126_by_200"]["wall_ms"] < 30000,
                            "checks": end["checks"]})
        return {"scope": "synthetic_paper", "same_cpu": True, "workers": count,
                "elapsed_s": round(time.monotonic() - started, 3), "jobs": reports}


def main():
    if not __debug__:
        raise SystemExit("Run without -O: verification requires assertions")
    parser = argparse.ArgumentParser()
    parser.add_argument("paper", type=Path)
    parser.add_argument("scratch", type=Path)
    args = parser.parse_args()
    cpu = min(os.sched_getaffinity(0))
    with tempfile.TemporaryDirectory(dir=args.scratch, prefix="paper-load-") as folder:
        results = [run(args.paper.resolve(), Path(folder), n, cpu) for n in (1, 2)]
        for result in results:
            print(json.dumps(result, separators=(",", ":")))
        assert all(j["under_30s"] and j["under_5s"] for r in results for j in r["jobs"])


if __name__ == "__main__":
    main()
