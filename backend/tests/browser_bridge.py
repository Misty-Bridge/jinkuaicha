"""A finite pipe to an isolated HTTP test instance. No web server or DB is configured by input."""
from __future__ import annotations
import base64
import json
import re
import sys
from market_http import local_market,ORIGINS

PUBLIC = re.compile(r"/api/v1/(?:health|funds(?:/[0-9]{6}(?:/(?:chart|holdings|est_nav|profit))?)?)(?:\?[^#\s]*)?")


def message(data):
    print(json.dumps(data,separators=(",",":"),ensure_ascii=True),flush=True)


def forward(api,req):
    if (req.get("method")!="GET" or not PUBLIC.fullmatch(req.get("path",""))
            or req.get("origin") not in ORIGINS):
        return {"denied":True}
    answer=api.request(req["path"],headers={"Origin":req["origin"],"Accept":"application/json"})
    keys={"access-control-allow-origin","cache-control","content-type","vary"}
    return dict(status=answer.status,
                headers={k:v for k,v in answer.headers.items() if k in keys},
                body=base64.b64encode(answer.body).decode("ascii"))


def serve(api,handler):
    message({"ready":True,"program":api.binary,"public":getattr(api,"public_boundaries",None)})
    for _ in range(600):
        line=sys.stdin.buffer.readline(1048576)
        if not line:
            return
        req=json.loads(line)
        if req.get("stop") is True:
            return
        try:
            reply=handler(api,req)
        except Exception:
            reply={"rejected":True}
        message({**reply,"id":req["id"]})
    raise RuntimeError("local test request budget exhausted")


if __name__=="__main__":
    if sys.argv[1:] not in [["--local-market"], ["--local-market","--legacy-storage"]]:
        raise SystemExit("explicit local mode required")
    with local_market(port=28087, worker_tables="--legacy-storage" not in sys.argv) as service:
        serve(service,forward)
