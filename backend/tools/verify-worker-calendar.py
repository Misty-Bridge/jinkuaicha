"""Private PG14 only. Exercise the calendar-enabled worker, never run its loop.

All dates, records and document bodies below are invented test data. The two
URLs are compared as local metadata. Nothing in this test downloads, exports
or installs a calendar outside the disposable database.
"""
from datetime import date, timedelta
from hashlib import sha256
import json
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from isolation import Sandbox


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"))


def digest(value):
    return sha256(canonical(value).encode()).hexdigest()


def synthetic(year):
    # Keep both test schedules deterministic, including the 2027 Friday reopening on Monday.
    stamp = 1798243200000  # Dec 26, 2026
    sse, szse = {
        2026: (("/disclosure/announcement/general/c/c_20251222_10802507.shtml", "2025-12-22"),
               ("/disclosure/notice/general/t20251222_618087.html", "2025-12-22")),
        2027: (("/disclosure/dealinstruc/closed/c/c_20261224_10842072.shtml", "2026-12-24"),
               ("/disclosure/notice/general/t20261223_624535.html", "2026-12-23")),
    }[year]
    closures = (("元旦", 1, 1), ("春节", 2, 9), ("清明节", 4, 7),
                ("劳动节", 5, 4), ("端午节", 6, 8), ("中秋节", 9, 8), ("国庆节", 10, 6))
    days = {d.isoformat(): d.weekday() < 5 for d in
            (date(year, 1, 1) + timedelta(days=i) for i in range(365))}

    def zh(d):
        weekday = "一二三四五六日"[d.weekday()]
        return f"{d.month}月{d.day}日（星期{weekday}）"

    reopens, clauses = [], []
    for label, month, day in closures:
        closed = date(year, month, day)
        resumed = closed + timedelta(days=1)
        assert closed.weekday() < 5
        while resumed.weekday() >= 5:
            resumed += timedelta(days=1)
        days[closed.isoformat()] = False
        reopens.append(resumed.isoformat())
        clauses.append(f"<p>{label}：{zh(closed)}休市，{zh(resumed)}起照常开市。</p>")

    sources, originals = {}, {}
    for name, domain, (path, published), head, body, venue in (
        ("sse", "www.sse.com.cn", sse, "article-infor", "allZoom", "上海证券交易所"),
        ("szse", "www.szse.cn", szse, "des-header", "des-content", ""),
    ):
        title = f"关于{venue}{year}年部分节假日休市安排的通知"
        if name == "sse" and year == 2027:
            title = f"{year}年休市安排"
        html = (f'<!DOCTYPE html><html><head><title>TEST ONLY</title></head>'
                f'<body><section class="{head}">{published}</section>'
                f'<div class="{body}">合成测试，不可用于交易。{title}。{year}年休市安排'
                + "".join(clauses) + "</div></body></html>")
        originals[name] = html.encode()
        sources[name] = {"url": f"https://{domain}{path}", "document_date": published,
                         "sha256": sha256(originals[name]).hexdigest(), "fetched_ms": stamp,
                         "calendar_sha256": digest(days), "reopens": reopens,
                         "explicit_weekends": [], "format": "annual-notice-cn"}
    doc = {"schema": "cn.exchange.calendar.v1", "timezone": "Asia/Shanghai", "year": year,
           "scope": "schedule", "reader": "exchange-v1", "valid_from": f"{year}-01-01",
           "valid_until": f"{year}-12-31", "open_days": sum(days.values()),
           "closed_days": len(days) - sum(days.values()), "days": days, "sources": sources,
           "verified_ms": stamp, "usable_from_ms": stamp}
    doc["version"] = digest(doc)
    return doc, originals


def revisions(db, archive):
    """Use real archive previews and receipts from a separate, temporary role."""
    db.sql("""
        CREATE ROLE qa_archive LOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE NOBYPASSRLS;
        GRANT SELECT ON archive_daily, fund_category, fund_info, fund_daily, trade_calendar, job_log,
            jkc_ingest_quote, jkc_ingest_zero, jkc_ingest_listing, jkc_ingest_roster,
            jkc_archive_revision, jkc_archive_authority TO qa_archive;
        GRANT INSERT,UPDATE ON fund_daily TO qa_archive;
        GRANT INSERT ON jkc_archive_revision TO qa_archive;
        INSERT INTO jkc_archive_authority(first_day,last_day) VALUES('2026-09-07','2026-09-09');
        INSERT INTO fund_category SELECT n::text,'LOF' FROM generate_series(160101,160118) n;
        INSERT INTO fund_info(code,name,market,index_code)
            SELECT n::text,'Synthetic ' || n,'SZ','index' FROM generate_series(160101,160118) n;
    """)
    codes = db.sql("SELECT code FROM fund_category ORDER BY code").splitlines()
    assert len(codes) == 20
    receipts = {}
    for day, count in (("2026-09-07", 19), ("2026-09-09", 20)):
        old = {"trade_date": day, "expected": 20, "saved": 18, "codes": codes[:18],
               "missing_codes": codes[18:], "partial": True, "coverage_ok": False,
               "universe": 20, "excluded": {}, "zero_codes": [], "price_saved": 18}
        db.sql(f"""
            INSERT INTO fund_daily(code,trade_date,close,volume,data_source)
                SELECT code,'{day}',1,100,'tencent_kline' FROM fund_category ORDER BY code LIMIT {count}
                ON CONFLICT DO NOTHING;
            INSERT INTO archive_daily(trade_date,due_at,state,run_id,attempts,expected,saved,receipt,updated_at)
                VALUES('{day}',date '{day}' + interval '32 hours 30 minutes','manual','legacy',3,
                       20,18,'{canonical(old)}',date '{day}' + interval '32 hours 31 minutes')
            ON CONFLICT(trade_date) DO UPDATE SET attempts=3,expected=20,saved=18,receipt=excluded.receipt;
        """)
        args = [archive, "--day", day]
        env = db.runtime("qa_archive")
        preview = json.loads(db.run(args, env=env).stdout)
        assert preview["expected"] == 20 and preview["price_saved"] == count
        applied = db.run([*args, "--apply", "--expect", preview["fingerprint"]], env=env, check=False)
        assert applied.returncode == (3 if count == 19 else 0), applied.stderr[:100]
        receipt = json.loads(applied.stdout)
        assert receipt["verified"] and receipt["state"] == ("partial" if count == 19 else "complete")
        assert receipt["legacy"]["receipt_hash"] == digest(old)
        receipts[day] = receipt
    db.sql("DELETE FROM jkc_archive_authority")
    return receipts


def cross_check(db, archive, preflight):
    receipts = revisions(db, archive)
    preflight("ready", True)
    for day, receipt in receipts.items():
        other = [*receipt["codes"][:-1], "160200"]
        alternate = sorted(other + receipt["missing_codes"])
        cases = {
            "empty": {},
            "unverified": {**receipt, "verified": False},
            "roster": {**receipt, "codes": other, "expected_codes": alternate},
            "legacy": {**receipt, "legacy": {**receipt["legacy"], "receipt_hash": "e" * 64}},
            "extra_zero": {**receipt, "zero_codes": [receipt["codes"][0]]},
            "day": {**receipt, "trade_date": "2026-09-06"},
            "expected": {**receipt, "expected_codes": alternate},
        }
        for label, changed in cases.items():
            db.sql(f"UPDATE jkc_archive_revision SET receipt='{canonical(changed)}' "
                   f"WHERE trade_date='{day}'")
            try:
                preflight("cutover_archive_conflict")
            except AssertionError as exc:
                raise AssertionError(f"unexpected cutover state for {day}/{label}") from exc
        db.sql(f"UPDATE jkc_archive_revision SET receipt='{canonical(receipt)}' "
               f"WHERE trade_date='{day}'")
        preflight("ready", True)
    assert db.sql("SELECT count(*) FROM archive_daily WHERE state='manual'") == "2"
    assert db.sql("SELECT count(*) FROM jkc_archive_revision") == "2"
    for day, receipt in receipts.items():
        assert json.loads(db.sql(f"SELECT receipt FROM jkc_archive_revision WHERE trade_date='{day}'")) == receipt


def settle(db, adapter, cli):
    """Use the real guarded library with an injected time only in this QA executable."""
    day = "2026-09-10"
    plan = cli("--takeover-plan", day)
    aliases = {"maintenance": "slow_query", "nav": "fetch_nav", "info": "fetch_info"}
    slots = []
    stopped, checked = day + "T09:11:06+08:00", day + "T09:11:09+08:00"
    for job in plan["planned"]:
        kind = job["kind"]
        if kind not in aliases or not (job["due_at"] <= stopped < job["deadline"]):
            continue
        slots.append({"kind": kind, "legacy_kind": aliases[kind], "slot": job["slot"],
                      "due_at": job["due_at"], "deadline": job["deadline"], "observed_at": checked,
                      "state": "unattempted" if kind == "info" else "complete", "evidence_sha256": digest(job)})
    assert {s["kind"] for s in slots} == set(aliases)
    packet = {"schema": "jkc.worker.cutover.v2", "legacy_log_id": 0, "day": day, "timezone": "Asia/Shanghai",
              "stopped_at": stopped, "checked_at": checked, "expires_at": day + "T09:13:10+08:00",
              "plan_sha256": plan["plan_sha256"], "legacy_sha256": digest("synthetic stopped writer"),
              "legacy_active": False, "pending": 0, "inflight": 0, "writers": 0, "slots": slots}
    db.sql("""
        ALTER TABLE jkc_ingest_cutover ALTER COLUMN imported_at
          SET DEFAULT '2026-09-10T09:11:10.750+08'::timestamptz
    """)

    def submit(payload=packet, reason=None):
        result = db.run([adapter], env=db.runtime(), text=canonical(payload), check=False)
        if reason:
            assert result.returncode == 3 and result.stderr.splitlines()[-1:] == [reason], (
                result.returncode, reason, result.stderr.splitlines()[-1:])
            assert db.sql("SELECT count(*) FROM jkc_ingest_cutover") == "0"
            assert db.sql("SELECT count(*) FROM jkc_ingest_job") == "0"
        else:
            assert result.returncode == 0, result.returncode
            return json.loads(result.stdout)

    submit({**packet, "inflight": 1}, "cutover_busy")
    submit({**packet, "slots": slots[1:]}, "cutover_missing")
    submit({**packet, "plan_sha256": "a" * 64}, "cutover_plan")
    db.sql("REVOKE SELECT(sse_body) ON jkc_calendar_release FROM qa_worker")
    submit(reason="cutover_calendar_conflict")
    db.sql("GRANT SELECT(sse_body) ON jkc_calendar_release TO qa_worker")
    db.sql("UPDATE archive_daily SET updated_at='2026-09-10T09:11:07+08' WHERE trade_date='2026-09-07'")
    submit(reason="cutover_legacy_resumed")
    db.sql("UPDATE archive_daily SET updated_at='2026-09-08T08:31:00+08' WHERE trade_date='2026-09-07'")
    for old in ("2026-09-07", "2026-09-09"):
        table = f"jkc_archive_revision WHERE trade_date='{old}'"
        original = json.loads(db.sql("SELECT receipt FROM " + table))
        db.sql(f"UPDATE jkc_archive_revision SET receipt='{{}}' WHERE trade_date='{old}'")
        submit(reason="cutover_archive_conflict")
        db.sql(f"UPDATE jkc_archive_revision SET receipt='{canonical(original)}' WHERE trade_date='{old}'")
    # An older missing dispatch is not covered by the latest successful day.
    # Keep exact originals off the worker role and restore after each failure.
    db.sql("""
        CREATE TABLE qa_dispatch AS SELECT * FROM archive_daily WHERE trade_date='2026-09-07';
        CREATE TABLE qa_revision AS SELECT * FROM jkc_archive_revision WHERE trade_date='2026-09-07';
        DELETE FROM jkc_archive_revision WHERE trade_date='2026-09-07';
        DELETE FROM archive_daily WHERE trade_date='2026-09-07';
    """)
    submit(reason="cutover_archive_conflict")
    db.sql("INSERT INTO jkc_archive_revision SELECT * FROM qa_revision")
    submit(reason="cutover_archive_conflict")
    db.sql("INSERT INTO archive_daily SELECT * FROM qa_dispatch")
    db.sql("REVOKE SELECT(due_at) ON archive_daily FROM qa_worker")
    submit(reason="cutover_archive_conflict")
    db.sql("GRANT SELECT(due_at) ON archive_daily TO qa_worker")
    result = submit()
    assert result["state"] == "settled" and result["applied"] and result["previous_day"] == "2026-09-09"
    assert result["previous_state"] == "complete" and result["packet_sha256"] == digest(packet)
    assert result["retained"] == 2 and result["eligible"] == 1 and not result["archive_enabled"]
    before = db.sql("SELECT count(*) FROM jkc_ingest_job")
    assert int(before) > 52 and db.sql("SELECT count(*) FROM jkc_ingest_cutover") == "1"
    assert db.sql("SELECT count(*) FROM jkc_ingest_job WHERE kind='archive' AND day<'2026-09-10'") == "0"
    assert db.sql("SELECT count(*) FROM jkc_ingest_job WHERE state='retained' AND attempt=0 "
                  "AND result->>'reason'='legacy_owner'") == "2"
    assert db.sql("SELECT state FROM jkc_ingest_job WHERE kind='info' AND day='2026-09-10'") == "ready"
    assert db.sql("SELECT count(*) FROM jkc_ingest_attempt") == "0"
    repeat = submit()
    assert repeat["state"] == "idempotent" and not repeat["applied"]
    assert db.sql("SELECT count(*) FROM jkc_ingest_job") == before
    after = cli("--preflight", day)
    assert after["can_start"] and after["previous_archive_ok"] and after["registered"]


def check(binary, archive, adapter):
    with Sandbox() as db:
        db.schema("storage/schema.sql", "ingest/schema.sql", "ingest/worker.sql", "storage/archive.sql")
        db.sql("""
            REVOKE CREATE ON SCHEMA public FROM PUBLIC;
            REVOKE TEMPORARY ON DATABASE postgres FROM PUBLIC;
            CREATE ROLE qa_worker LOGIN NOINHERIT NOSUPERUSER NOCREATEDB NOCREATEROLE NOBYPASSRLS;
        """)
        db.sql("\\set worker qa_worker\n\\set market_only 1\n" +
               (ROOT / "ingest/worker-grants.sql").read_text())
        doc, original = synthetic(2026)
        db.sql(f"""
            INSERT INTO trade_calendar
                SELECT d::date,v::boolean FROM jsonb_each_text('{canonical(doc["days"])}') t(d,v);
            INSERT INTO archive_daily(trade_date,due_at,state,run_id,updated_at)
                VALUES('2026-09-09','2026-09-10 08:30+08','manual','synthetic','2026-09-09 20:00+08');
            INSERT INTO fund_category VALUES('160025','LOF'),('510025','ETF');
            INSERT INTO fund_info(code,name,market,index_code) VALUES('160025','Synthetic','SZ','index'),
                ('510025','Synthetic ETF','SH','index');
            INSERT INTO fund_daily(code,trade_date,close,volume,data_source)
                VALUES('160025','2026-09-09',1,100,'tencent_kline');
        """)
        checks = 0

        def cli(mode, day="2026-09-10", *, reject=False):
            nonlocal checks
            assert mode in ("--plan", "--preflight", "--takeover-plan")
            result = db.run([binary, mode, day], env=db.runtime(), check=not reject)
            checks += 1
            if reject:
                assert result.returncode != 0 and "cutover_calendar_conflict" in result.stderr
                return
            return json.loads(result.stdout)

        def preflight(expected, ready=False, day="2026-09-10"):
            result = cli("--preflight", day)
            assert result["mode"] == expected and result["can_start"] == ready, result["mode"]
            return result

        def plan(day, trading):
            result = cli("--plan", day)
            assert result["calendar"]["trading"] is trading
            rows = [job for job in result["planned"] if job["kind"] == "realtime"]
            assert len(rows) == (52 if trading else 0)
            if trading is None:
                assert not result["planned"]
                cli("--takeover-plan", day, reject=True)
                return
            signed = cli("--takeover-plan", day)
            assert signed.pop("plan_sha256") == digest(signed)
            assert signed["planned"] == result["planned"] and signed["trading"] is trading
            return result["planned"]

        def install(doc, original):
            db.sql(f"""
                INSERT INTO jkc_calendar_release(trade_year,version,manifest,sse_body,szse_body)
                VALUES ({doc["year"]},'{doc["version"]}','{canonical(doc)}',
                        decode('{original["sse"].hex()}','hex'),decode('{original["szse"].hex()}','hex'));
            """)

        preflight("calendar_scope")
        db.schema("calendar/schema.sql")
        preflight("calendar_scope")
        db.sql("GRANT SELECT(trade_year,version,manifest,sse_body,szse_body) "
               "ON jkc_calendar_release TO qa_worker")
        preflight("calendar_unregistered")
        install(doc, original)

        def blocked(issue):
            report = preflight("cutover_archive_conflict")
            assert not report["previous_archive_ok"] and report["previous_archive_issue"] == issue, report["previous_archive_issue"]

        blocked("prior_origin_scope")
        db.sql("GRANT SELECT(singleton,activated_at) ON archive_activation TO qa_worker")
        blocked("prior_origin_scope")
        db.sql("GRANT SELECT(due_at) ON archive_daily TO qa_worker")
        blocked("prior_activation_unknown")
        db.sql("INSERT INTO archive_activation VALUES(true,'2026-09-07T10:00:00+08')")
        # The newest dispatch exists. An older open day after activation lost both ledgers.
        blocked("prior_both_missing")
        db.sql("""INSERT INTO archive_daily(trade_date,due_at,state,run_id,updated_at)
                  VALUES('2026-09-07','2026-09-08 08:30+08','manual','earlier','2026-09-08 08:31+08')""")
        preflight("ready", True)
        for grant in ("SELECT ON archive_activation", "SELECT(run_id) ON archive_daily",
                      "UPDATE(due_at) ON archive_daily"):
            db.sql(f"GRANT {grant} TO qa_worker")
            if grant.startswith("UPDATE"):
                preflight("writer_scope")
            else:
                blocked("prior_origin_scope")
            db.sql(f"REVOKE {grant} FROM qa_worker")
            db.sql("GRANT SELECT(singleton,activated_at) ON archive_activation TO qa_worker")
        db.sql("REVOKE SELECT(activated_at) ON archive_activation FROM qa_worker")
        blocked("prior_origin_scope")
        db.sql("GRANT SELECT(activated_at) ON archive_activation TO qa_worker")
        db.sql("UPDATE archive_daily SET due_at=due_at+interval '1 microsecond' WHERE trade_date='2026-09-07'")
        blocked("prior_dispatch_mismatch")
        db.sql("UPDATE archive_daily SET due_at=due_at-interval '1 microsecond' WHERE trade_date='2026-09-07'")
        preflight("ready", True)
        plan("2026-09-10", True)
        plan("2026-09-08", False)
        switch = ("UPDATE trade_calendar SET is_trading=NOT is_trading "
                  "WHERE trade_date IN ('2026-09-08','2026-09-10')")
        db.sql(switch)
        preflight("calendar_conflict")
        for day in ("2026-09-08", "2026-09-10"):
            plan(day, None)
        db.sql(switch)
        preflight("ready", True)
        db.sql("DELETE FROM trade_calendar WHERE trade_date='2026-04-08'")
        preflight("calendar_conflict")
        db.sql("INSERT INTO trade_calendar VALUES('2026-04-08',true)")
        db.sql("GRANT SELECT(installed_at) ON jkc_calendar_release TO qa_worker")
        preflight("calendar_scope")
        db.sql("REVOKE SELECT(installed_at) ON jkc_calendar_release FROM qa_worker")
        db.sql("REVOKE SELECT(sse_body) ON jkc_calendar_release FROM qa_worker")
        preflight("calendar_scope")
        db.sql("GRANT SELECT(sse_body) ON jkc_calendar_release TO qa_worker")
        db.sql("GRANT INSERT(trade_date) ON trade_calendar TO qa_worker")
        preflight("calendar_scope")
        db.sql("REVOKE INSERT(trade_date) ON trade_calendar FROM qa_worker")
        db.sql("DELETE FROM jkc_calendar_release")
        changed = dict(original)
        changed["sse"] = changed["sse"].replace("起照常开市".encode(), b"bad")
        altered = json.loads(canonical(doc))
        altered["sources"]["sse"]["sha256"] = sha256(changed["sse"]).hexdigest()
        del altered["version"]
        altered["version"] = digest(altered)
        install(altered, changed)
        preflight("calendar_proof")
        plan("2026-09-10", None)
        db.sql("DELETE FROM jkc_calendar_release")
        install(doc, original)
        preflight("ready", True)
        db.sql("UPDATE archive_daily SET state='running'")
        preflight("legacy_busy")
        db.sql("UPDATE archive_daily SET state='manual',receipt='{}'")
        preflight("cutover_archive_conflict")
        db.sql("UPDATE archive_daily SET receipt=NULL")
        preflight("ready", True)
        assert db.sql("SELECT count(*) FROM jkc_archive_revision") == "0"
        cross_check(db, archive, preflight)

        assert db.sql("SELECT count(*) FROM jkc_ingest_cutover") == "0"
        assert db.sql("SELECT count(*) FROM jkc_ingest_job") == "0"
        # Rehearse the last trading day, New Year's Day and the next opening.
        # Only the real, calendar-linked worker may evaluate these authorizations.
        dec, holiday, jan = "2026-12-31", "2027-01-01", "2027-01-04"
        preflight("calendar_upcoming", day=dec)
        cli("--takeover-plan", dec, reject=True)
        upcoming, bodies = synthetic(2027)
        db.sql(f"""
            INSERT INTO trade_calendar
                SELECT d::date,v::boolean FROM jsonb_each_text('{canonical(upcoming["days"])}') t(d,v);
            INSERT INTO fund_daily(code,trade_date,close,volume,data_source)
                VALUES('160025','2026-12-31',1,100,'tencent_kline');
        """)
        preflight("calendar_upcoming", day=dec)
        preflight("calendar_unregistered", day=jan)
        install(upcoming, bodies)
        settle(db, adapter, cli)
        jobs = db.sql("SELECT count(*) FROM jkc_ingest_job")
        # Cross-year preflight on the registered worker validates the original
        # takeover boundary, not an unearned receipt from a future morning.
        first = preflight("ready", True, day=jan)
        assert first["previous_trade"] == dec and first["calendar_certified"]
        assert preflight("ready", True, holiday)["previous_trade"] == dec
        actions = plan(dec, True)
        assert [j["due_at"] for j in actions if j["kind"] == "archive"] == [holiday + "T08:30:00+08:00"]
        assert not any(j["kind"] == "archive" for j in plan(holiday, False))
        plan(jan, True)
        for damaged, reason, probe in (("2026-04-08", "calendar_previous", jan),
                                       ("2027-04-08", "calendar_upcoming", dec)):
            change = f"UPDATE trade_calendar SET is_trading=NOT is_trading WHERE trade_date='{damaged}'"
            db.sql(change)
            preflight(reason, day=probe)
            cli("--takeover-plan", probe, reject=True)
            db.sql(change)
        preflight("ready", True, day=jan)
        assert db.sql("SELECT count(*) FROM jkc_calendar_release") == "2"
        assert db.sql("SELECT count(*) FROM jkc_ingest_job") == jobs
        assert db.sql("SELECT count(*) FROM jkc_ingest_cutover") == "1"
        print(f"PASS {checks} worker CLI checks, two archive receipts, ten rollbacks and one verified replay")


if __name__ == "__main__":
    if not __debug__ or len(sys.argv) != 4:
        raise SystemExit("usage: python3 -I -B tools/verify-worker-calendar.py WORKER ARCHIVE SETTLEMENT_TEST")
    check(*(Path(arg).resolve(strict=True) for arg in sys.argv[1:]))
