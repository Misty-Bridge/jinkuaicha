"""Independent v1 public-market client contract; consumes JSON only, never fetches."""
from __future__ import annotations

import datetime as dt
import json
import math
from decimal import Decimal
import re

SHANGHAI = dt.timezone(dt.timedelta(hours=8))
BOARD_SIZE = {"lof": 600, "etf": 2400}
RATE_TOLERANCE = Decimal("0.00500001")


class Violation(ValueError):
    pass


def require(ok, key):
    if not ok:
        raise Violation(key)


def day(s):
    require(isinstance(s, str) and re.fullmatch(r"[0-9]{4}-[0-9]{2}-[0-9]{2}", s), "invalid day")
    try:
        return dt.date.fromisoformat(s)
    except ValueError as exc:
        raise Violation("invalid day") from exc


def instant(s):
    require(isinstance(s, str) and re.fullmatch(
        r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]+)?(?:Z|[+-][0-9]{2}:[0-9]{2})", s),
        "timestamp must include offset")
    try:
        return dt.datetime.fromisoformat(s.replace("Z", "+00:00")).astimezone(SHANGHAI)
    except ValueError as exc:
        raise Violation("invalid timestamp") from exc


def decode(text):
    def object_exact(pairs):
        out = dict(pairs)
        require(len(pairs)==len(out), "duplicate JSON member")
        return out

    def invalid(_):
        raise Violation("not finite")

    try:
        return json.loads(text, object_pairs_hook=object_exact, parse_constant=invalid)
    except (json.JSONDecodeError, UnicodeError) as exc:
        raise Violation("not JSON") from exc


def ok(doc):
    require(type(doc) is dict and type(doc.get("code")) is int and doc["code"]==0
            and "data" in doc, "bad success envelope")
    return doc["data"]


def num(v):
    return type(v) in (float, int) and math.isfinite(v)


def marker(obj, name, comparison):
    value = obj.get(name)
    require(value is None or (num(value) and comparison(value)), name)
    return value


def tri(row, key):
    require(key in row and (row[key] is None or type(row[key]) is bool), key)
    return row[key]


def ticker(code):
    require(isinstance(code,str) and re.fullmatch("[0-9]{6}",code), "six-digit code")
    return code


def quote(row, baseline, *, chart=False):
    require(type(row) is dict, "row type")
    require({"price","nav","nav_date","premium_rate"} <= row.keys(), "quote keys")
    if chart:
        stamp = day(row.get("date"))
    else:
        ticker(row.get("code"))
        require(isinstance(row.get("name"),str) and row["name"].strip(), "missing name")
        require({"price_date","trade_date","price_time","latest_nav","latest_nav_date","is_stale"}
                <= row.keys(), "source dates")
        stamp = day(row["price_date"]) if row["price_date"] is not None else None
        if row.get("trade_date") is not None:
            day(row["trade_date"])
        price_time = row["price_time"]
        if price_time is not None:
            require(instant(price_time).date()==stamp, "quote time/date mismatch")
        latest = marker(row, "latest_nav", lambda n:n>0)
        require((latest is None)==(row["latest_nav_date"] is None), "latest NAV pair")
        if latest is not None:
            day(row["latest_nav_date"])
        suspended=tri(row,"is_suspended")
        if "status_unknown" in row:
            require(row["status_unknown"] is (suspended is None), "status_unknown")
        if row.get("suspension_status")=="unknown":
            require(suspended is None, "unknown is not trading")
        tri(row,"can_purchase")
        if row.get("purchase_status")=="suspended":
            require(row["can_purchase"] is not True, "suspended purchase")
        if "filter_amount" in row:
            require(row["filter_amount"]==row.get("amount"), "filter unit")
        require(type(row["is_stale"]) is bool, "is_stale")
    price=marker(row,"price",lambda n:n>0)
    nav=marker(row,"nav",lambda n:n>0)
    require((nav is None)==(row["nav_date"] is None), "NAV pair")
    nd=day(row["nav_date"]) if nav is not None else None
    if nd and stamp:
        require(nd<=stamp, "future NAV used")
    if price is not None:
        require(stamp is not None,"missing price day")
    for field in ("volume","amount"):
        marker(row,field,lambda n:n>=0)
    rate=marker(row,"premium_rate",lambda _:True)
    comparable=(price is not None and nav is not None and stamp is not None
                and (chart or stamp==baseline))
    if not chart:
        require(row["is_stale"] is (not comparable), "staleness")
    if not comparable:
        require(rate is None and row.get("profit_premium_rate") is None,
                "reference with current premium")
    else:
        require(rate is not None,"missing comparable premium")
        target=(Decimal(str(price))/Decimal(str(nav))-1)*100
        require(abs(target-Decimal(str(rate)))<=RATE_TOLERANCE,"premium precision")
        if target==0:
            require(rate==0, "false flat")
        if rate!=0:
            require((rate>0)==(target>0), "premium direction")
    return comparable


def board(doc, mode, previous=None):
    rows=ok(doc)
    meta=doc.get("meta")
    require(isinstance(rows,list) and rows and type(meta) is dict,"nonempty board")
    for key,value in (("page",1),("total_pages",1),("size",BOARD_SIZE[mode]),("total",len(rows))):
        require(type(meta.get(key)) is int and meta[key]==value,key)
    require(len(rows)<=meta["size"],"overfull page")
    require(meta.get("filter_mode",mode)==mode,"filter mode")
    baseline=day(meta.get("latest_trading_date"))
    generated=instant(meta.get("generated_at") or meta.get("data_timestamp"))
    raw_time=meta.get("source_time")
    source=instant(raw_time) if raw_time is not None else None
    if source:
        require(source.date()==baseline,"source day")
        require(source <= generated+dt.timedelta(seconds=30),"future publication source")
    require(meta.get("data_type") in ("closing","realtime"), "publication type")
    require(meta.get("realtime_available") is (meta["data_type"]=="realtime"),"availability")
    current=set()
    result={}
    for row in rows:
        comparable=quote(row,baseline)
        code=row["code"]
        require(code not in result,"duplicate code")
        require(row.get("category",mode.upper())==mode.upper(),"wrong board")
        result[code]=row
        if comparable:
            current.add(code)
    if previous is not None:
        require(previous["mode"]==mode and len(rows)>=len(previous["rows"]),"board shrink")
        require(baseline>=previous["baseline"] and generated>=previous["generated"],"batch regression")
        if previous["source"] is not None:
            if source:
                require(source>=previous["source"],"source regression")
            else:
                require(meta["data_type"]=="closing" and current and
                        all(not row.get("price_time") for row in rows)
                        and (baseline>previous["baseline"] or current>=previous["current"]),
                        "unverified source loss")
    return {"mode":mode,"rows":result,"current":current,"source":source,
            "baseline":baseline,"generated":generated}


def detail(doc, code, snapshot):
    row=ok(doc)
    require(isinstance(row,dict) and row.get("code")==code,"detail identity")
    meta=doc.get("meta") or row.get("meta") or {}
    baseline=day(meta.get("latest_trading_date"))
    quote(row,baseline)
    ref=snapshot["rows"][code]
    if baseline==snapshot["baseline"] and row.get("batch_id")==ref.get("batch_id"):
        for key in ("price_date","price","nav_date","nav","premium_rate","is_stale"):
            require(row[key]==ref[key],"same version mismatch: "+key)
    return row


def chart(doc, limit):
    rows=ok(doc)
    require(isinstance(rows,list) and len(rows)<=limit, "chart length")
    prior=None
    for row in rows:
        quote(row,None,chart=True)
        date=day(row["date"])
        require(not prior or prior<date,"non-increasing date")
        prior=date
    return rows
