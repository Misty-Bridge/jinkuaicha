"""No live services. Exercise the release probe against a loopback-only fixture."""
import copy
import json
from http.server import BaseHTTPRequestHandler, HTTPServer
import subprocess
import sys
import threading
from urllib.parse import parse_qsl, urlencode

PROGRAM = sys.argv[1]
BASE = {"status": "ok", "market": True, "latest_trading_date": "2026-10-16"}
LOF = "/api/v1/funds?filter_mode=lof&page=1&size=600"
ETF = "/api/v1/funds?filter_mode=etf&page=1&size=2400"


def fixture(state):
    paths = {"/healthz": {"status": "alive"}, "/readyz": copy.deepcopy(state),
             "/api/v1/health": {"code": 0, "data": copy.deepcopy(state)}}
    for p, size in [(LOF, 600), (ETF, 2400)]:
        paths[p] = {"code": 0, "meta": {"page": 1, "size": size, "total": 1,
                                      "latest_trading_date": BASE["latest_trading_date"]},
                    "data": [{"code": "999999", "name": "Synthetic", "price": 1.1,
                              "category": "LOF" if p == LOF else "ETF", "price_date": BASE["latest_trading_date"],
                              "is_stale": False, "nav": 1.0, "premium_rate": 10}]}
    return paths


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        # Query order depends on the installed cpp-httplib version.
        path, separator, query = self.path.partition("?")
        path += separator + urlencode(sorted(parse_qsl(query, keep_blank_values=True)))
        self.server.visited.append(path)
        if any(k in self.headers for k in ("Cookie", "Authorization", "Proxy-Authorization")):
            self.server.auth = True
        value = self.server.paths.get(path)
        data = value if isinstance(value, bytes) else json.dumps(value).encode()
        self.send_response(self.server.status if self.path == "/readyz" else 200)
        self.send_header("Cache-Control", self.server.cache)
        self.send_header("Content-Type", self.server.mime)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError):
            pass


def main():
    count = 0
    with HTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.02})
        thread.start()

        def check(role="market", *, state=BASE, boards=False, change=None, expected=1,
                  mime="application/json; charset=utf-8", status=200, cache="no-store"):
            nonlocal count
            server.paths = fixture(state)
            server.auth, server.visited = False, []
            server.mime, server.status, server.cache = mime, status, cache
            if change:
                change(server.paths)
            args = [PROGRAM, role, str(server.server_port)] + (["--boards"] if boards else [])
            run = subprocess.run(args, capture_output=True, timeout=8, check=False)
            if run.returncode != expected or server.auth or b"Synthetic" in run.stdout + run.stderr:
                raise AssertionError((count, expected, run.returncode))
            if expected == 0 and server.visited != list(server.paths)[:5 if boards else 3]:
                raise AssertionError("unexpected request fan-out")
            if expected == 2 and server.visited:
                raise AssertionError("argument rejection must precede I/O")
            count += 1

        try:
            check(expected=0)
            check(boards=True, expected=0)
            check("identity", state={"status": "ok", "identity": True}, expected=0)
            check("modules", state=dict(BASE, identity=True, modules=True), expected=0)
            check("identity", boards=True, expected=2)
            check("unknown", expected=2)
            check("identity")
            check("modules")
            check(state=dict(BASE, identity=True))
            check(state=dict(BASE, latest_trading_date="2026-02-29"))
            check(status=503)
            check(status=302)
            check(mime="text/html")
            check(cache="public")
            for bad in (b'{"status":"down","status":"alive"}', b'{"status":"alive"}extra',
                        b'{"status":"alive"}' + b" " * 16384, b"<html>ok</html>"):
                check(change=lambda obj: obj.update({"/healthz": bad}))
            check(change=lambda obj: obj["/api/v1/health"].update(code=False))
            check(change=lambda obj: obj["/api/v1/health"]["data"].update(latest_trading_date="2026-10-17"))
            check(boards=True, change=lambda obj: obj[ETF]["meta"].update(total=2))
            check(boards=True, change=lambda obj: obj[ETF]["data"][0].update(code="99999X"))
            check(boards=True, change=lambda obj: obj[LOF]["data"][0].update(price="1.1"))
            check(boards=True, change=lambda obj: obj[LOF].update(code=1))
            check(boards=True, change=lambda obj: obj[ETF]["data"][0].update(category="LOF"))
            check(boards=True, change=lambda obj: obj[LOF]["data"][0].update(is_stale=True))
            check(boards=True, change=lambda obj: obj[ETF]["data"][0].update(price_date="2026-10-15"))
            check(boards=True, change=lambda obj: obj[ETF]["data"][0].update(nav=0))
            check(boards=True, change=lambda obj: obj[LOF]["data"][0].update(price=None))
            check(boards=True, expected=0, change=lambda obj: obj[ETF]["data"][0].update(
                is_stale=True, price_date="2026-10-15", premium_rate=None))

            def duplicate(obj):
                obj[ETF]["meta"]["total"] = 2
                obj[ETF]["data"] *= 2

            check(boards=True, change=duplicate)
        finally:
            server.shutdown()
            thread.join()
    print(count, "probe checks passed")


def services(server, profile, identity):
    import os
    from pathlib import Path
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "backend" / "tests"))
    from market_http import local_market
    from identity_http import isolated_accounts

    os.environ["JKC_TEST_SERVER"] = str(Path(server).resolve(strict=True))

    def run(app, role, *args, expected=0):
        if app.proc.poll() is not None:
            raise AssertionError("fixture exited")
        result = subprocess.run([PROGRAM, role, str(app.port), *args], timeout=25,
                                capture_output=True, check=False)
        if result.returncode != expected:
            raise AssertionError((role, result.returncode, result.stderr))

    if profile != "identity":
        with local_market(worker_tables=False) as market:
            run(market, "market", "--boards")
            run(market, "identity", expected=1)
        with local_market(with_data=False, worker_tables=False) as empty:
            run(empty, "market", expected=1)
    if identity == "1":
        with isolated_accounts(role="identity", enabled=False) as accounts:
            run(accounts, "identity")
            run(accounts, "market", expected=1)
        if profile == "full":
            from test_modules import split_services
            with split_services() as (_, rules):
                run(rules, "modules")
                run(rules, "identity", expected=1)
    print("Local PG14 probe verified for", profile)


if __name__ == "__main__":
    if len(sys.argv) == 2:
        main()
    else:
        services(*sys.argv[2:])
