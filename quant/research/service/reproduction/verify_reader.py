"""Offline reader check on a local-only or paper snapshot. No vendor calls."""
from argparse import ArgumentParser
from concurrent.futures import ThreadPoolExecutor
from hashlib import sha256
from http.client import HTTPConnection
import json
from math import ceil
from os import environ, sched_getaffinity, sysconf
from pathlib import Path
from socket import create_server
from statistics import median
from subprocess import Popen, DEVNULL, TimeoutExpired
import time
import tempfile
import shutil


def one(port, path="/style/api/selection", status=200, method="GET"):
    req = HTTPConnection("127.0.0.1", port, timeout=6)
    try:
        start = time.monotonic_ns()
        req.request(method, path, headers={"Connection": "close"})
        reply = req.getresponse()
        body = reply.read()
        duration = (time.monotonic_ns()-start)/1e6
        assert status == reply.status, (status, reply.status)
        if status == 200:
            assert reply.headers["Cache-Control"] == "private, no-store"
            assert reply.headers["Content-Type"].startswith("application/json")
            assert reply.headers["X-Content-Type-Options"] == "nosniff"
        return body, duration
    finally:
        req.close()


def usage(pid):
    stats = Path(f"/proc/{pid}/stat").read_text().split()
    cpu = (int(stats[13])+int(stats[14]))/sysconf("SC_CLK_TCK")
    hwm = next(int(l.split()[1]) for l in Path(f"/proc/{pid}/status").read_text().splitlines() if l.startswith("VmHWM:"))
    return cpu, hwm


def main():
    if not __debug__:
        raise SystemExit("Run without -O: verification requires assertions")
    parser = ArgumentParser()
    parser.add_argument("reader", type=Path)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--requests", type=int, default=32, choices=(16, 32, 64))
    args=parser.parse_args()
    raw=json.loads((args.directory/"current.json").read_bytes())
    assert raw["scope"] in ("paper","local") and len(raw["funds"])==200
    with create_server(("127.0.0.1", 0)) as sock:
        port = sock.getsockname()[1]
    loader = [environ["TEST_LOADER"], "--library-path",environ["TEST_LIBS"]] if "TEST_LOADER" in environ else []
    with tempfile.TemporaryDirectory(prefix="c5-projection-") as scratch:
        public=Path(scratch)
        shutil.copyfile(args.directory/"current.json",public/"current.json")
        with Popen(["taskset","-c",str(min(sched_getaffinity(0))),*loader,args.reader,public,str(port)], stdin=DEVNULL,
                   stdout=DEVNULL, stderr=DEVNULL) as worker:
            try:
                for attempt in range(100):
                    try:
                        first, initial=one(port)
                        break
                    except OSError:
                        assert worker.poll() is None and attempt<99
                        time.sleep(.02)
                data=json.loads(first)
                assert len(data["funds"])==200 and data["scope"]==raw["scope"]
                assert data["version"]==raw["hash"] and data["strategy"]=="strict-z2.v1"
                print(json.dumps({"scope":data["scope"],"bytes":len(first),"initial_ms":round(initial,3),
                    "funds":200,"digest":sha256(first).hexdigest()}))
                one(port,"/style/api/selection?anything=1",503)
                one(port,"/style/",404)
                one(port,status=404,method="POST")
                def check(_):
                    value, latency=one(port)
                    assert value==first
                    return latency
                for jobs in (1,4,8):
                    with ThreadPoolExecutor(max_workers=jobs) as pool:
                        cpu0,_=usage(worker.pid)
                        start=time.monotonic_ns()
                        timings=sorted(pool.map(check,range(args.requests)))
                        seconds=(time.monotonic_ns()-start)/1e9
                        cpu1,peak=usage(worker.pid)
                    print(json.dumps({"concurrency":jobs,"n":args.requests,
                        "p50_ms":round(median(timings),3),"p95_ms":round(timings[ceil(.95*len(timings))-1],3),
                        "rps":round(args.requests/seconds,2),"cpu_seconds":round(cpu1-cpu0,3),
                        "hwm_kib":peak,"errors":0}))
                    assert peak<64*1024
                if raw["scope"]=="paper":
                    assert "prior_model" in raw and data["model"]["status"]=="active"
                    denied = {}
                    def revoke(ver):
                        denied[ver]=raw["generated_ms"]+1
                        marker={"versions":denied}
                        compact=lambda x:json.dumps(x,separators=(",",":"),sort_keys=True).encode()
                        marker["hash"]=sha256(compact(marker)).hexdigest()
                        tmp=public/"withdrawn.tmp"
                        tmp.write_bytes(compact(marker))
                        tmp.replace(public/"withdrawn.json")
                        return json.loads(one(port)[0])
                    after=revoke(raw["prior_model"])
                    assert all("previous" not in row["style"] and row["nav"]["status"]=="accepted"
                               for row in after["funds"])
                    stopped=revoke(raw["model"]["version"])
                    assert "model" not in stopped and stopped["stale"]
                    assert all(not set(f).intersection(("style","adjusted_bp","price","nominal_bp")) and
                               f["nav"]=={"status":"expired"} and f["direction"]=="expired"
                               for f in stopped["funds"])
                    (public/"withdrawn.json").write_text("{}")
                    one(port,status=503)
                    print(json.dumps({"undo_prior_and_active":True,"invalid_marker_blocked":True}))
            finally:
                worker.terminate()
                try:
                    worker.wait(3)
                except TimeoutExpired:
                    worker.kill()
                    worker.wait()


if __name__ == "__main__":
    main()
