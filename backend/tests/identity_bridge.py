"""One-shot Chrome bridge for the unmodified classic UI and test-only C++ services.

No URL or DSN from the browser can set the request destination. The test launcher
must use isolated, offline browser contexts with no profile/storage carried over.
"""
from __future__ import annotations

import base64
import json
import re
import sys

from browser_bridge import PUBLIC, forward, serve
from identity_http import isolated_accounts, local_message, mailbox_ready
from market_http import ORIGINS

ROUTES = {
    "GET": re.compile(r"(?:auth/(?:capabilities|me|avatar)|watchlist|settings)"),
    "POST": re.compile(r"(?:auth/(?:register|verify|recover|reset|login|logout|password)|watchlist)"),
    "PUT": re.compile(r"(?:auth/(?:me|avatar)|settings)"),
    "PATCH": re.compile(r"auth/me"),
    "DELETE": re.compile(r"watchlist/[0-9]{6}"),
}
RESPONSE_HEADERS = {
    "access-control-allow-origin", "access-control-allow-methods",
    "access-control-allow-headers", "access-control-max-age",
    "cache-control", "content-type", "vary", "x-content-type-options",
}
ADDRESS = re.compile(r"[a-z0-9]{1,28}@example\.invalid")


def handle(api, req):
    if req.get("localMail") in ("verify", "reset"):
        # Generated only on demand for an outstanding row of this disposable DB.
        return {"value": local_message(api.box, req["localMail"], req["address"])}
    origin = req.get("origin")
    path = req.get("path", "")
    verb = req.get("method", "")
    if origin not in ORIGINS:
        return {"denied": True}
    if PUBLIC.fullmatch(path):
        return forward(api, req)
    if not path.startswith("/api/v1/"):
        return {"denied": True}
    actual = req.get("requestMethod") if verb=="OPTIONS" else verb
    if actual not in ROUTES or not ROUTES[actual].fullmatch(path[8:]):
        return {"denied": True}
    headers = {"Origin": origin, "Accept": "application/json"}
    body = None
    if verb == "OPTIONS":
        headers["Access-Control-Request-Method"] = actual
        headers["Access-Control-Request-Headers"] = "authorization,content-type"
    else:
        if req.get("authorization"):
            # Sessions exist only inside the newly created private test instance.
            headers["Authorization"] = req["authorization"]
        media = req.get("contentType")
        if media:
            headers["Content-Type"] = media
        if req.get("body"):
            body = base64.b64decode(req["body"], validate=True)
            if media and media.split(";")[0] == "image/png":
                if path != "/api/v1/auth/avatar":
                    return {"denied": True}
            else:
                parsed = json.loads(body)
                if not isinstance(parsed,dict) or ("email" in parsed and not ADDRESS.fullmatch(parsed["email"])):
                    return {"denied": True}
        if path in ("/api/v1/auth/register", "/api/v1/auth/recover"):
            mailbox_ready(api.box)
    response = api.request(path, method=verb, headers=headers, body=body)
    return {
        "status": response.status,
        "headers": {k:v for k,v in response.headers.items() if k in RESPONSE_HEADERS},
        "body": base64.b64encode(response.body).decode("ascii"),
    }


if __name__ == "__main__":
    if sys.argv[1:] != ["--local-identity"]:
        raise SystemExit("explicit local mode required")
    with isolated_accounts(port=28095) as service:
        mailbox_ready(service.box)
        serve(service, handle)
