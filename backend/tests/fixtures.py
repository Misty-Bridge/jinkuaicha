"""Deterministic synthetic archive fixtures, no recorded names, prices or payloads."""
from __future__ import annotations
import datetime as dt
import hashlib
import json
from collections import Counter

BEIJING = dt.timezone(dt.timedelta(hours=8))
# Monday/Tuesday with the same trading-week geometry as 2026-12-28 and 29.
MON = "2024-12-23"
TUE = "2024-12-24"


def sql_json(value):
    return "'" + json.dumps(value, ensure_ascii=False, separators=(",", ":")).replace("'", "''") + "'::jsonb"


def before(day):
    d = dt.date.fromisoformat(day) - dt.timedelta(days=1)
    while d.weekday() > 4:
        d -= dt.timedelta(days=1)
    return str(d)


def market(code):
    return "SH" if code.startswith("5") else "SZ"


def quote(day, code, traded=True, batch="q1"):
    return dict(code=code, market=market(code), trade_date=day, batch_id=batch,
                timestamp=day+"T15:05:00+08:00", realtime_price=1.02 if traded else 1.0,
                prev_close=1.0, volume=100 if traded else 0,
                realtime_amount=10200 if traded else 0,
                suspension_status="trading" if traded else "unknown",
                is_suspended=False if traded else None, fetch_source="tencent")


def bundle(day, codes, zeros, batch="q1"):
    rows = {code: quote(day, code, code not in zeros, batch) for code in codes}
    meta = dict(phase="closing", trade_date=day, batch_id=batch,
                generated_at=day+"T15:05:04+08:00", source_time=day+"T15:05:00+08:00",
                oldest_time=day+"T15:05:00+08:00", expected=len(codes), count=len(codes),
                tradable_active=len(codes)-len(zeros))
    return {"quotes": rows, "meta": meta}


def proof(day, code, control, batch="q1"):
    assert market(code) == market(control)
    t = day+"T20:30:00+08:00"
    raw = int(day.replace("-", ""))
    def record(source, **kw):
        digest = hashlib.sha256(json.dumps(kw, sort_keys=True).encode()).hexdigest()
        return dict(source=source, at=t, sha256=digest, **kw)

    def item(key, traded):
        q = quote(day, key, traded, batch)
        name = "synthetic-" + key
        x = 1.02 if traded else 0
        amount = 10200 if traded else 0
        if market(key) == "SH":
            body = dict(code=key, date=raw, time=150500,
                        snap=[key, name, None, x, x, x, q["realtime_price"],
                              10000 if traded else 0, amount])
            return dict(code=key, quote=q, official=record("sse", sample=body), extra=None)
        px = "1.020" if traded else None
        body = dict(datetime=day+" 15:00", code="0",
                    data=dict(code=key, name=name, marketTime=day+" 15:00:00", close="1.000",
                              open=px, high=px, low=px, now=px, volume=100 if traded else None,
                              amount=amount))
        ts = int(dt.datetime.fromisoformat(day+"T15:30:00+08:00").timestamp())
        feed = record("eastmoney", sample=dict(f12=key, f13=0, f14=name, f2=1020 if traded else 0,
                                               f5=100 if traded else 0, f6=amount, f124=ts, f297=raw))
        return dict(code=key, quote=q, official=record("szse", sample=body), extra=feed)

    one, positive = item(code, False), item(control, True)
    if one["extra"]:
        combined = [row["extra"]["sample"] for row in (one, positive)]
        for row in (one, positive):
            row["extra"]["sha256"] = hashlib.sha256(json.dumps(combined).encode()).hexdigest()
    return dict(**one, day=day, market=market(code), batch_id=batch, v=1, control=positive,
                history=record("tencent_kline", code=code, rows=[[before(day), 1, 1, 1, 1, 100]]))


def configure(box):
    box.schema("storage/schema.sql", "ingest/schema.sql", "storage/archive.sql")
    box.sql("""
      CREATE ROLE qa_worker LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
      REVOKE CREATE ON SCHEMA public FROM PUBLIC;
      GRANT USAGE ON SCHEMA public TO qa_worker;
      GRANT SELECT ON ALL TABLES IN SCHEMA public TO qa_worker;
      GRANT INSERT ON jkc_archive_revision TO qa_worker;
      GRANT INSERT,UPDATE ON fund_daily TO qa_worker;
      ALTER TABLE fund_daily ALTER COLUMN suspension_status SET DEFAULT 'trading';
    """)


def codes_for(n):
    return [f"{(501000+i//2 if i % 2 == 0 else 160000+i//2):06}" for i in range(n)]


def seed(box, day=MON, *, n=20, zero_count=1, witnessed=1, late=0,
         legacy=False, authorize=True, unknown_count=0, multiboard=True, ordered_codes=None):
    assert 0 <= witnessed <= zero_count < n and 0 <= late < n-zero_count
    codes = codes_for(n) if ordered_codes is None else list(ordered_codes)
    if len(codes) != n or len(set(codes)) != n or any(
            len(c) != 6 or not c.isascii() or not c.isdigit() for c in codes):
        raise ValueError("fixture roster must contain n different six-digit symbols")
    zeros = codes[n-zero_count:]
    saved = codes[:n-zero_count-late]
    pending = codes[n-zero_count-late:n-zero_count]
    closing = bundle(day, codes, zeros)
    proof_codes = zeros[:witnessed]
    sql = ["""
      BEGIN;
      TRUNCATE trade_calendar, fund_category, fund_daily, fund_info, fund_holdings, fund_fee,
        job_log, archive_daily, jkc_ingest_quote, jkc_ingest_zero, jkc_ingest_listing,
        jkc_ingest_roster, jkc_archive_authority, jkc_archive_revision;
    """, f"""
      INSERT INTO trade_calendar
      SELECT d::date, extract(isodow FROM d)<=5
      FROM generate_series(date '{day}'-14, date '{day}'+1, '1 day') d;
      INSERT INTO fund_category
      SELECT c, CASE WHEN right(c,1) IN ('0','1') AND {str(multiboard).lower()} THEN 'ETF'
               ELSE 'LOF' END FROM jsonb_array_elements_text({sql_json(codes)}) c;
      INSERT INTO jkc_ingest_roster(day,code,category) SELECT '{day}',code,category FROM fund_category;
      INSERT INTO fund_info(code,name,market,listing_date,fund_type,redeem_days,qdii_quota_status)
      SELECT code,'QA '||code,CASE WHEN left(code,1)='5' THEN 'SH' ELSE 'SZ' END,
             date '{day}'-11,'index',NULL,NULL
      FROM fund_category WHERE NOT ({sql_json(pending)} ? code::text);
      INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav,nav_date,nav_source,data_source)
      SELECT code,'{before(day)}',1,100,10000,1,'{before(day)}','lsjz','tencent_kline' FROM fund_category;
      INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav,nav_date,nav_source,data_source)
      SELECT code,'{day}',1.02,100,10200,1,'{day}','lsjz','tencent_kline'
      FROM fund_category WHERE NOT ({sql_json(zeros)} ? code::text);
      INSERT INTO fund_daily(code,trade_date,nav,nav_date,nav_source)
      SELECT c,'{day}',1,'{day}','lsjz' FROM jsonb_array_elements_text({sql_json(zeros)}) c;
      INSERT INTO jkc_ingest_quote(day,phase,batch_id,generated_at,quotes,meta)
      VALUES ('{day}','closing','q1','{day}T15:05:04+08:00',{sql_json(closing["quotes"])},{sql_json(closing["meta"])});
    """]
    if authorize:
        sql.append(f"INSERT INTO jkc_archive_authority(first_day,last_day) VALUES ('{day}','{day}');")
    if unknown_count:
        sql.append(f"""UPDATE fund_daily SET suspension_status='unknown'
           WHERE trade_date='{day}' AND {sql_json(zeros[-unknown_count:])} ? code::text;""")
    for code in proof_codes:
        control = codes[0] if market(code) == 'SH' else codes[1]
        e = proof(day, code, control)
        sql.append(f"INSERT INTO jkc_ingest_zero(day,code,batch_id,evidence) VALUES ('{day}','{code}','q1',{sql_json(e)});")
    if legacy:
        old = dict(expected=n, saved=len(saved), codes=saved, missing_codes=pending+zeros,
                   excluded={}, universe=n, pending_info_codes=pending, price_saved=len(saved))
        sql.append(f"""INSERT INTO archive_daily(trade_date,due_at,state,run_id,attempts,expected,saved,receipt)
          VALUES ('{day}',date '{day}'+interval '32 hours 30 minutes','manual','legacy',3,{n},{len(saved)},{sql_json(old)});""")
    sql.append("COMMIT;")
    box.sql("\n".join(sql))
    return {"codes": codes, "zeros": zeros, "pending": pending,
            "saved": saved, "witnessed": proof_codes, "day": day}
