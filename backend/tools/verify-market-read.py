"""Offline compatibility test. Private PG14 only, no inherited DSNs or user fixtures."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import pwd
import re
import sys

if not __debug__:
    raise SystemExit("run without -O")

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from fixtures import TUE
from market_http import LocalMarket, ORIGINS, SIZES, accepted_close, public_boundaries, schema, seed_http
from release_fixture import CLOSE_BATCH
from isolation import Sandbox


def configure(box):
    schema(box, public_only=True, worker_tables=False)
    seed_http(box, worker_tables=False)
    box.sql("""
        ALTER ROLE qa_reader NOINHERIT CONNECTION LIMIT 2;
        ALTER ROLE qa_reader SET default_transaction_read_only = on;
        ALTER ROLE qa_reader SET statement_timeout = '1800ms';
        ALTER ROLE qa_reader SET lock_timeout = '120ms';
        ALTER ROLE qa_reader SET idle_in_transaction_session_timeout = '4s';
        ALTER ROLE qa_reader SET work_mem = '2MB';
        ALTER ROLE qa_reader SET max_parallel_workers_per_gather = 0;
        ALTER ROLE qa_reader SET search_path = pg_catalog, public;
    """)
    # Peer maps the unprivileged synthetic client only in this disposable cluster.
    user = pwd.getpwuid(box.run_as.get("user", os.getuid())).pw_name
    if not re.fullmatch(r"[\w.-]+", user):
        raise RuntimeError("unsupported local peer name")
    hba = box.data / "pg_hba.conf"
    hba.write_text("local postgres qa_reader peer map=market_fixture\n" + hba.read_text())
    (box.data / "pg_ident.conf").write_text("market_fixture " + user + " qa_reader\n")
    assert box.sql("SELECT count(*) FROM pg_hba_file_rules WHERE auth_method='peer' AND error IS NULL") == "1"
    assert box.sql("SELECT count(*) FROM pg_class WHERE relname LIKE 'jkc_ingest_%'") == "0"
    assert box.sql("SELECT current_setting('server_version_num')::int / 10000") == "14"
    public_boundaries(box)


def history(box):
    # An opt-in long and sparse history. Scatter part of the data by day and
    # part by instrument. Some codes have no prices, others have no NAVs.
    assert int(box.sql("SELECT count(*) FROM fund_daily")) == 11 * sum(SIZES.values())
    box.run([box.cli, "-qAtX", "-v", "ON_ERROR_STOP=1"], timeout=300, text=f"""
        SET statement_timeout='250s';
        SET work_mem='64MB';
        INSERT INTO fund_daily(code,trade_date,open,high,low,close,volume,amount,nav,nav_type,nav_date,
                               nav_source,data_source,suspension_status,premium_rate)
        SELECT code, d, 1, 1.02, 0.97,
            CASE WHEN code::int%61<>23 AND t%10<>6 THEN 1 END,
            CASE WHEN code::int%61<>23 AND t%8=0 THEN 500 END,
            CASE WHEN code::int%61<>23 AND t%8=0 THEN 500 END,
            CASE WHEN code::int%59<>24 THEN 1 END,'confirmed',
            CASE WHEN code::int%59<>24 THEN d END,'lsjz',
            CASE WHEN code::int%61<>23 THEN 'tencent_kline' END,'trading',0
        FROM (SELECT code, t, date '{TUE}'-60-t AS d
              FROM fund_info CROSS JOIN generate_series(1,1218) t) s
        ORDER BY CASE WHEN t<=230 THEN t ELSE code::int END,t,code;
        UPDATE fund_daily SET close=NULL,volume=NULL,amount=NULL,data_source=NULL
            WHERE code::int%61=23 AND trade_date>date '{TUE}'-60;
        UPDATE fund_daily SET nav=NULL,nav_date=NULL,nav_type=NULL
            WHERE code::int%59=24 AND trade_date>date '{TUE}'-60;
        CREATE INDEX market_fixture_day_code ON fund_daily(trade_date,code);
        CREATE INDEX market_fixture_status ON fund_daily(suspension_status);
        ANALYZE;
    """)
    assert int(box.sql("SELECT count(*) FROM fund_daily")) == 1229 * sum(SIZES.values())


def check(box, program):
    box.stop_pg()
    box.start_pg()
    result = box.run([box.cli, "-qAtX", "-v", "ON_ERROR_STOP=1"],
                     env={**box.runtime("qa_reader"), "PGOPTIONS": ""}, text="""
        SELECT current_setting('statement_timeout'),current_setting('lock_timeout'),
               current_setting('idle_in_transaction_session_timeout'),current_setting('work_mem'),
               current_setting('max_parallel_workers_per_gather'),current_setting('transaction_read_only');
    """)
    assert result.stdout.strip() == "1800ms|120ms|4s|2MB|0|on"
    api = LocalMarket(box, program=program)
    hashes = []
    try:
        api.start(env={"PGOPTIONS": "", "JKC_DB_POOL": "2", "JKC_THREADS": "2"})
        assert api.request("/readyz").status == 200
        for mode, page, size in [("lof", 1, 3), ("lof", 2, 3), ("etf", 1, 3),
                                 ("lof", 1, 600), ("etf", 1, 2400)]:
            path = f"/api/v1/funds?filter_mode={mode}&size={size}"
            if page > 1:
                path += f"&page={page}"
            r = api.request(path, headers={"Origin": ORIGINS[0], "Connection": "close"})
            assert r.status == 200 and r.headers.get("access-control-allow-origin") == ORIGINS[0]
            assert "set-cookie" not in r.headers
            body = r.json()
            data, meta = body["data"], body["meta"]
            assert body["code"] == 0 and meta["total"] == SIZES[mode]
            assert len(data) == min(size, SIZES[mode]) and meta["latest_trading_date"] == TUE
            assert len({f["code"] for f in data}) == len(data)
            assert all(f["category"].lower() == mode for f in data)
            hashes.append(hashlib.sha256(json.dumps(data, sort_keys=True, allow_nan=False).encode()).digest())
            if size == 600:
                by_code = {f["code"]: f for f in data}
                assert by_code["160007"]["is_suspended"] is True
                assert by_code["160012"]["price"] is None
                assert by_code["160012"]["is_suspended"] is not True
                assert by_code["160009"]["price_time"] is None
                assert by_code["160009"]["is_stale"]
            if len(hashes) == 1:
                print(f"Cold PG buffers and fresh market process, first page {r.elapsed:.1f} ms")
        assert hashes[0] != hashes[1]
        return hashes
    finally:
        api.stop()


def sparse_board(box):
    """Compare both SQL strategies under the real column grants in one read snapshot."""
    box.sql(f"""
        -- A sparse group with a price or NAV outside the near window, or none at all.
        INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav,nav_type,nav_date,
                               nav_source,data_source,suspension_status)
        SELECT code,date '{TUE}'-n,1.01,100,101,1,'confirmed',date '{TUE}'-n,'lsjz',
               'tencent_kline','trading'
        FROM fund_category CROSS JOIN generate_series(60,64) n
        WHERE code BETWEEN '160030' AND '160052';
        DELETE FROM fund_daily WHERE code BETWEEN '160030' AND '160059'
            AND trade_date>date '{TUE}'-60 AND trade_date<date '{TUE}'-2;
        UPDATE fund_daily SET close=NULL,amount=NULL,volume=NULL,data_source=NULL,
            nav=NULL,nav_date=NULL,nav_type=NULL
        WHERE code BETWEEN '160030' AND '160059' AND trade_date>=date '{TUE}'-2;
        UPDATE fund_daily SET suspension_status='suspended'
            WHERE code='160030' AND trade_date=date '{TUE}';
        UPDATE fund_daily SET volume=0,amount=0,data_source='verified_zero'
            WHERE code='160031' AND trade_date=date '{TUE}';
        -- The first NAV seen by trade date can predate an intermediate disclosure.
        UPDATE fund_daily SET nav_date=date '{TUE}'-90
            WHERE code='160032' AND trade_date=date '{TUE}'-60;
        UPDATE fund_daily SET close=NULL,volume=NULL,amount=NULL,data_source=NULL
            WHERE code BETWEEN '510030' AND '510059' AND trade_date>=date '{TUE}'-2;
    """)

    def query(name):
        text = (ROOT / "api" / name).read_text(encoding="utf8")
        return text.replace("$1", f"date '{TUE}'")

    for budget in (0, 32):
        result = box.sql(f"""
            BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;
            SET LOCAL jit=off;
            SET LOCAL effective_io_concurrency={budget};
            WITH indexed AS ({query('board.sql')}), keyed AS ({query('board_by_code.sql')})
            SELECT count(*),count(*) FILTER (WHERE to_jsonb(i) IS DISTINCT FROM to_jsonb(k))
            FROM indexed i FULL JOIN keyed k ON i.row->>'code'=k.row->>'code';
            COMMIT;
        """, user="qa_reader")
        assert result == f"{sum(SIZES.values())}|0", result
    print("Sparse board matches keyed reads with and without prefetch")


def receipts(box, program):
    """Keep a live board across committed changes. Never wait for cache expiry."""
    box.schema("ingest/schema.sql")
    accepted_close(box)
    public_boundaries(box)
    api = LocalMarket(box, program=program)

    def verify(price):
        reply = api.request("/api/v1/funds/160009")
        assert reply.status == 200
        doc = reply.json()
        row = doc["data"]
        assert doc["code"] == 0 and row["code"] == "160009"
        if price is None:
            assert doc["meta"]["batch_id"] is None and row["is_stale"]
            assert row["price_time"] is None and row["premium_rate"] is None
        else:
            assert doc["meta"]["batch_id"] == CLOSE_BATCH
            assert row["price_date"] == TUE and row["price"] == price and row["price_time"]

    try:
        api.start(env={"PGOPTIONS": "", "JKC_DB_POOL": "2", "JKC_THREADS": "2"})
        verify(1.02)
        box.sql("UPDATE jkc_ingest_attempt SET result=result-'writer_epoch'")
        verify(None)
        box.sql("UPDATE jkc_ingest_attempt SET result=(SELECT result FROM jkc_ingest_job WHERE id=1)")
        verify(1.02)
        # Reusing an ID must not keep the previous payload in memory.
        box.sql("""UPDATE jkc_ingest_quote SET quotes=jsonb_set(
            jsonb_set(quotes,'{160009,realtime_price}','1.03'),'{160009,realtime_amount}','10300')""")
        verify(1.03)
        box.sql("REVOKE SELECT ON public.jkc_market_release FROM qa_reader")
        verify(None)
        box.sql("GRANT SELECT ON public.jkc_market_release TO qa_reader")
        verify(1.03)
        box.sql("DELETE FROM jkc_ingest_cutover")
        verify(None)
    finally:
        api.stop()
    print("Live receipt withdrawal, restoration, replacement and permission changes passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("server", type=Path)
    parser.add_argument("--history", action="store_true")
    opts = parser.parse_args()
    with Sandbox() as box:
        configure(box)
        if opts.history:
            history(box)
        first = check(box, opts.server)
        if not opts.history:
            # A partial date index cannot prove the absence of a zero or halt.
            box.sql("""DROP INDEX idx_daily_date;
                       CREATE INDEX partial_day ON fund_daily(trade_date) WHERE close IS NOT NULL;""")
            assert first == check(box, opts.server)
            box.sql("CREATE INDEX leading_day ON fund_daily(trade_date,code)")
            assert first == check(box, opts.server)
            sparse_board(box)
            receipts(box, opts.server)
    print("Private PG14 read-only market replay passed")


if __name__ == "__main__":
    main()
