"""Offline PG14 exercise of authority, whole-year drift and the warm HTTP cache.
Every body, day, price and document below is synthetic. No notice is downloaded.
"""
import datetime as dt
from hashlib import sha256
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from isolation import Sandbox
from market_http import LocalMarket, schema, service_grants


def digest(obj):
    return sha256(json.dumps(obj, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def register(box, year, at):
    # Identity strings are checked as data only. Weekdays and closures are a
    # deliberately synthetic schedule, never an input to a worker or a trade.
    locations = {
        2026: (("/disclosure/announcement/general/c/c_20251222_10802507.shtml", "2025-12-22"),
               ("/disclosure/notice/general/t20251222_618087.html", "2025-12-22")),
        2027: (("/disclosure/dealinstruc/closed/c/c_20261224_10842072.shtml", "2026-12-24"),
               ("/disclosure/notice/general/t20261223_624535.html", "2026-12-23")),
    }
    locations = locations.get(year, (("/disclosure/dealinstruc/closed/", None),
                                     ("/English/services/trading/calendar/index.html", None)))
    start, end = dt.date(year, 1, 1), dt.date(year, 12, 31)
    dates = [start + dt.timedelta(days=i) for i in range((end - start).days + 1)]
    days = {d.isoformat(): d.weekday() < 5 and d.day != 15 for d in dates}
    opened = sum(days.values())
    doc = {"schema": "cn.exchange.calendar.v1", "timezone": "Asia/Shanghai", "year": year,
           "scope": "schedule", "verified_ms": at, "usable_from_ms": at,
           "valid_from": start.isoformat(), "valid_until": end.isoformat(),
           "open_days": opened, "closed_days": len(days) - opened, "days": days, "sources": {}}
    for i, name in enumerate(("sse", "szse")):
        suffix, published = locations[i]
        doc["sources"][name] = {"url": "https://www.sse.com.cn" + suffix if not i
                                else "https://www.szse.cn" + suffix,
                                "fetched_ms": at, "document_date": published,
                                "sha256": sha256(bytes(str(i) * 600, "ascii")).hexdigest(),
                                "calendar_sha256": digest(days)}
    version = digest(doc)
    doc["version"] = version
    box.sql(f"""
        INSERT INTO trade_calendar SELECT d::date,v::boolean FROM
            jsonb_each_text('{json.dumps(days)}') z(d,v);
        INSERT INTO jkc_calendar_release(trade_year,version,manifest,sse_body,szse_body)
          VALUES ({year},'{version}','{json.dumps(doc)}',repeat('0',600)::bytea,repeat('1',600)::bytea);
    """)


def test(binary):
    with Sandbox() as box:
        schema(box, public_only=True, worker_tables=False)
        box.schema("calendar/schema.sql")
        date = dt.date.fromisoformat(box.sql("SELECT current_date"))
        stamp = int(box.sql("SELECT floor(extract(epoch FROM current_timestamp)*1000)::bigint"))
        if date.month == 1 and date.day <= 5:
            register(box, date.year - 1, stamp)
        register(box, date.year, stamp)
        box.sql("""
            INSERT INTO fund_category VALUES('160001','LOF');
            INSERT INTO fund_info(code,name,market,fund_type) VALUES('160001','Synthetic','SZ','index');
            INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav,nav_date,nav_type,nav_source,data_source)
              SELECT '160001',max(trade_date),1.05,100,10500,1,max(trade_date),'confirmed','lsjz','tencent_kline'
              FROM trade_calendar WHERE is_trading AND trade_date<current_date;
        """)
        app = LocalMarket(box, program=binary)
        checks = 0

        def check(status):
            nonlocal checks
            for path in ("/api/v1/funds/160001", "/readyz", "/api/v1/health",
                         "/api/v1/funds?filter_mode=lof", "/api/v1/funds/batch?codes=160001"):
                res = app.request(path)
                assert res.status == status and res.headers["cache-control"] == "no-store", (path, res.status)
                obj = res.json()
                if status == 503:
                    assert obj["code"] == 503 and "data" not in obj
                elif path == "/readyz":
                    assert obj["market"] is True and obj["status"] == "ok"
                else:
                    assert obj["code"] == 0 and obj["data"]
                checks += 1

        try:
            app.start(env={"JKC_MARKET_REQUIRE_CALENDAR": "1"})
            check(503)
            service_grants(box, "postgres", "market", "qa_reader")
            assert box.sql("""SELECT NOT has_table_privilege('jkc_calendar_release','SELECT')
                AND NOT has_column_privilege('jkc_calendar_release','sse_body','SELECT')
                AND NOT has_column_privilege('jkc_calendar_release','szse_body','SELECT')
                AND NOT has_any_column_privilege('jkc_calendar_probe','SELECT')
                AND NOT has_any_column_privilege('jkc_calendar_release','INSERT, UPDATE')
                AND NOT has_any_column_privilege('trade_calendar','INSERT, UPDATE')""", user="qa_reader") == "t"
            check(200)
            swap = f"""UPDATE trade_calendar SET is_trading=NOT is_trading
                WHERE trade_date IN (SELECT min(trade_date) FROM trade_calendar
                  WHERE extract(year FROM trade_date)={date.year} GROUP BY is_trading)"""
            box.sql(swap)
            check(503)
            box.sql("""UPDATE trade_calendar t SET is_trading=(r.manifest->'days'->>t.trade_date::text)::boolean
                        FROM jkc_calendar_release r WHERE extract(year FROM t.trade_date)=r.trade_year""")
            check(200)
            box.sql("REVOKE SELECT(manifest) ON jkc_calendar_release FROM qa_reader")
            check(503)
            service_grants(box, "postgres", "market", "qa_reader")
            check(200)
            box.sql("ALTER TABLE jkc_calendar_release RENAME TO missing_calendar")
            check(503)
            box.sql("ALTER TABLE missing_calendar RENAME TO jkc_calendar_release")
            check(200)
            box.sql("DELETE FROM trade_calendar WHERE trade_date=current_date")
            check(503)
            assert app.request("/healthz").status == 200
        finally:
            app.stop()
    print(f"PASS {checks} calendar checks with restricted market grants")


if __name__ == "__main__":
    if not __debug__ or len(sys.argv) != 2:
        raise SystemExit("usage: python3 -I -B tools/verify-market-calendar.py SERVER")
    test(Path(sys.argv[1]).resolve(strict=True))
