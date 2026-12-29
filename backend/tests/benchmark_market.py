"""Bounded, reproducible timing on synthetic local data; no host/DSN parameters.
Only runs on an explicit command. Prints metrics, never response payloads.
"""
from __future__ import annotations
from concurrent.futures import ThreadPoolExecutor
from collections import Counter
from contextlib import closing
import hashlib
import http.client
import json
import math
import os
from pathlib import Path
import statistics
import sys
import threading
import time

from fixtures import TUE
from isolation import ROOT
from market_http import HOST, ROOT as FUNDS, Response, local_market, list_path
from public_contract import board,chart,ok

PATHS = {
   "lof_600":list_path("lof"),
   "etf_2400":list_path("etf"),
   "first50":FUNDS+"?filter_mode=lof&size=50",
   "page2":FUNDS+"?page=2&filter_mode=lof&size=50",
   "exact":FUNDS+"?search=511764",
   "detail":FUNDS+"/160003",
   "chart30":FUNDS+"/160003/chart?days=30",
   "batch":FUNDS+"/batch?codes=160001,160003,511764",
}
MIX=("first50","page2","exact","detail","chart30","batch")


def summarize(samples, *, jitter=None):
    valid=[v for v in samples if v[0]=="ok"]
    times=sorted(ms for _,ms,_ in valid)
    sizes=[n for _,_,n in valid]
    total=len(samples)
    def pct(p):
        return round(times[math.ceil(len(times)*p)-1],3) if times else None
    result=dict(n=total,errors=total-len(valid),failed_pct=round(100*(total-len(valid))/total,3),
                p50_ms=pct(.5),p95_ms=pct(.95),max_ms=pct(1.0),
                bytes_mean=round(statistics.mean(sizes)) if sizes else None,
                failures=dict(Counter(key for key,_,_ in samples if key!="ok")))
    if len(times)>=100:
        result["p99_ms"]=pct(.99)
    if jitter is not None:
        result["wall_ms"]=round(jitter*1000,2)
        result["success_rps"]=round(len(valid)/jitter,1)
    return result


def check(label,doc):
    data=ok(doc)
    if label in {"lof_600","etf_2400"}:
        mode=label.split("_")[0]
        snapshot=board(doc,mode)
        assert len(snapshot["rows"])=={"lof":412,"etf":1764}[mode]
    elif label in {"first50","page2"}:
        assert len(data)==50 and doc["meta"]["total"]==412
        assert doc["meta"]["page"]==(1 if label=="first50" else 2)
        assert all(x["category"]=="LOF" for x in data)
    elif label=="exact":
        assert [row["code"] for row in data]==["511764"]
    elif label=="detail":
        assert data["code"]=="160003" and data["premium_rate"]==-1.24
    elif label=="chart30":
        assert chart(doc,30)[-1]["premium_rate"]==-1.24
    else:
        assert {row["code"] for row in data}=={"160001","160003","511764"}


def measured(api,label):
    try:
        r=api.request(PATHS[label])
        if r.status!=200:
            return f"http_{r.status}",r.elapsed,len(r.body)
        # Validation deliberately starts after the full body has been read.
        check(label,r.json())
        return "ok",r.elapsed,len(r.body)
    except Exception as e:
        return type(e).__name__,0,0


def sql_timing(db):
    text=(ROOT/"api/board.sql").read_text(encoding="utf8")
    sql="EXPLAIN (ANALYZE, BUFFERS, FORMAT JSON, TIMING OFF) "+text.replace("$1",f"date '{TUE}'")
    result={}
    for i in range(3):
        record=json.loads(db.sql(sql,user="qa_reader"))[0]
        plan=record["Plan"]
        result[str(i+1)]={"execution_ms":record["Execution Time"],"plan_ms":record["Planning Time"],
             "rows":plan["Actual Rows"],"hit_blocks":plan["Shared Hit Blocks"],
             "temp_read_blocks":plan["Temp Read Blocks"],"temp_written_blocks":plan["Temp Written Blocks"]}
    return {"sql_sha256":hashlib.sha256(text.encode()).hexdigest(),"runs":result}


def status(proc):
    rows=Path(f"/proc/{proc.pid}/status").read_text().splitlines()
    return {k:int(v.split()[0]) for k,v in (line.split(":",1) for line in rows if ":" in line)
            if k in {"VmHWM","VmRSS","Threads"}}


def micros(samples):
    return [round(ms * 1000) if kind == "ok" else None for kind, ms, _ in samples]


def split_visit(api, label):
    """Track connect separately to avoid attributing accept-queue delay to SQL."""
    if api.proc.poll() is not None:
        raise RuntimeError("test server exited")
    try:
        with closing(http.client.HTTPConnection(HOST, api.port, timeout=12)) as connection:
            start = time.perf_counter()
            connection.connect()
            connected = time.perf_counter()
            connection.request("GET", PATHS[label])
            r = connection.getresponse()
            headers = time.perf_counter()
            body = r.read()
            finish = time.perf_counter()
        response = Response(r.status, {k.lower(): v for k, v in r.getheaders()}, body,
                            1000 * (finish - start))
        if r.status != 200:
            return (f"http_{r.status}", response.elapsed, len(body)), None
        check(label, response.json())
        phases = dict(path=label, connect_us=round((connected - start) * 1e6),
                      response_us=round((headers - connected) * 1e6),
                      body_us=round((finish - headers) * 1e6))
        return ("ok", response.elapsed, len(body)), phases
    except Exception as e:
        return (type(e).__name__, 0, 0), None


def refresh_bursts(api, pairs):
    """Pair synchronized stale and warm reads, measuring contention at the cache boundary."""
    reports = []
    clients = 16
    with ThreadPoolExecutor(max_workers=clients) as pool:
        for attempt in range(pairs):
            # Longer than the 2-second market snapshot lifetime. No DB mutations are needed.
            time.sleep(2.075)
            for label in ("expired", "warm"):
                gate = threading.Barrier(clients, timeout=8)

                def visit(index):
                    gate.wait()
                    return split_visit(api, MIX[(index + attempt) % len(MIX)])

                samples, timings = zip(*pool.map(visit, range(clients)))
                reports.append(dict(phase=label, pair=attempt + 1, raw_us=micros(samples),
                                    memory_kib=status(api.proc), timings=timings,
                                    **summarize(samples)))
    return reports


def benchmark(pairs, arenas):
    slots=sorted(os.sched_getaffinity(0))
    # Children inherit this affinity. Only the test runner, its server and private DB are affected.
    os.sched_setaffinity(0,slots[:2])
    report={"time_utc":time.strftime("%Y-%m-%dT%H:%M:%SZ",time.gmtime()),
            "environment":{"api_threads":4,"db_pool":4,"test_cpus":len(slots[:2]),"symbols":2176,
              "network":"loopback plain HTTP/1.1, new connection per request, no compression",
              "processes":"runner, PG and server share up to 2 logical processors"}}
    with local_market(port=28089) as api:
        if arenas:
            api.stop()
            api.start(env={"MALLOC_ARENA_MAX": "2"})
        report["environment"]["malloc_arena_max"] = 2 if arenas else "default"
        report["binary_sha256"]=api.binary
        report["postgres"]=api.box.sql("SHOW server_version_num")
        before=status(api.proc)
        first=measured(api,"lof_600")
        assert first[0]=="ok"
        report["first_board_ms"]=round(first[1],3)
        report["first_board_bytes"]=first[2]
        visits={label:[] for label in PATHS}
        for label in PATHS:
            assert measured(api,label)[0]=="ok"
        # Rotate phase to distribute the 2 s refresh across hot-request groups.
        cases=list(PATHS)
        for i in range(41):
            for label in cases[i%len(cases):]+cases[:i%len(cases)]:
                visits[label].append(measured(api,label))
        report["sequential"]={k:summarize(v) for k,v in visits.items()}
        report["mixed"]={}
        report["mixed_us"]={}
        for concurrency in (1,4,8,16,32):
            with ThreadPoolExecutor(max_workers=concurrency) as pool:
                start=time.monotonic()
                samples=list(pool.map(lambda i:measured(api,MIX[i%len(MIX)]),range(192)))
                wall=time.monotonic()-start
            report["mixed"][str(concurrency)]=summarize(samples,jitter=wall)
            report["mixed_us"][str(concurrency)]=micros(samples)
        report["refresh_bursts"]=refresh_bursts(api, pairs)
        report["memory_kib"]={"initial":before,"end":status(api.proc)}
        report["server_role_connections"]=int(api.box.sql(
            "SELECT count(*) FROM pg_stat_activity WHERE usename='qa_reader'"))
        # Free the application's four slots before using a new process with the same read role.
        api.stop()
        report["db"]=sql_timing(api.box)
        report["total_timed"] = (sum(len(x) for x in visits.values()) + 192 * 5 + 1
                                 + sum(b["n"] for b in report["refresh_bursts"]))
        # Compact integer microsecond samples for independent percentile checks.
        report["sequential_us"]={k:micros(v) for k,v in visits.items()}
    return report


if __name__=="__main__":
    choices = [["--local-synthetic"], ["--local-synthetic", "--memory"],
               ["--local-synthetic", "--memory", "--two-arenas"]]
    if not __debug__ or sys.argv[1:] not in choices:
        raise SystemExit("requires --local-synthetic [--memory [--two-arenas]] with assertions enabled")
    summary=benchmark(12 if "--memory" in sys.argv else 3, "--two-arenas" in sys.argv)
    print(json.dumps(summary,sort_keys=True,separators=(",",":")))
    if (any(x["errors"] for group in ("mixed","sequential") for x in summary[group].values())
            or any(b["errors"] for b in summary["refresh_bursts"])):
        raise SystemExit(1)
