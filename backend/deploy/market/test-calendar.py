"""Local QA only. Emit invented calendar rows to the temporary PG14 fixture."""
import os
from pathlib import Path
import runpy
import socket
import sys

assert __debug__ and not sys.stdout.isatty()
assert {name for _, name in socket.if_nameindex()} == {"lo"}
assert os.environ["PGUSER"] == "jkc_synthetic" and os.environ["PGHOST"].startswith("/tmp/jkc01-pg.")
qa = runpy.run_path(str(Path(__file__).resolve().parents[2] / "tools/verify-worker-calendar.py"))
for year in (2026, 2027):
    doc, source = qa["synthetic"](year)
    print(f"""
        INSERT INTO jkc_calendar_release(trade_year,version,manifest,sse_body,szse_body)
        VALUES ({year},'{doc["version"]}','{qa["canonical"](doc)}',
                decode('{source["sse"].hex()}','hex'),decode('{source["szse"].hex()}','hex'));
    """)
