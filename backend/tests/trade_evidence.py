"""Replays across independent market and archive fixtures. All records are synthetic."""
from __future__ import annotations

from dataclasses import dataclass
import json
from pathlib import Path
import re

from fixtures import MON, TUE, bundle, configure, seed, sql_json
from isolation import Sandbox
from market_http import ROOT, list_path, local_market
from public_contract import ok


@dataclass(frozen=True)
class Bar:
    label: str
    valid: bool
    volume: int | None = 1200
    amount: int | None = 1320
    high: float | None = 1.12
    low: float | None = 1
    opening: float | None = 1.05
    source: str = "tencent_kline"


# A zero in a rounded turnover field is tolerated only for Tencent/K-line or
# a closing quote with strictly positive lots whose upper bound is < 10,000.
# Adjacent samples deliberately straddle that exact boundary.
BARS = (
    Bar("normal", True),
    Bar("close_equal_high", True, high=1.1),
    Bar("flat", True, high=1.1, low=1.1, opening=1.1),
    Bar("old_no_amount", True, amount=None),
    Bar("old_sparse", True, amount=None, volume=None, high=None, low=None, opening=None),
    Bar("old_turnover_zero", False, amount=0),
    Bar("old_missing_volume_zero_amount", False, volume=None, amount=0),
    Bar("negative_amount", False, amount=-1),
    Bar("negative_volume", False, volume=-1),
    Bar("no_trade", False, volume=0, amount=0),
    Bar("close_above_range", False, low=1.00, high=1.01, opening=1),
    Bar("close_below_range", False, low=1.11, high=1.20, opening=1.12),
    Bar("open_above_range", False, opening=1.13),
    Bar("open_below_range", False, opening=.98),
    Bar("reversed_range", False, high=1.05, low=1.11),
    Bar("one_sided_upper_bound", False, low=None, high=1.01, opening=None),
    Bar("one_sided_lower_bound", False, low=1.11, high=None, opening=None),
    Bar("placeholder_positive_price", False, source="verified_zero"),
    Bar("placeholder_no_volume", False, volume=None, source="verified_zero"),
    Bar("quote_close", True, source="qt_close"),
    Bar("quote_missing_volume", False, source="qt_close", volume=None),
    Bar("quote_missing_amount", True, source="qt_close", amount=None),
    Bar("quote_amount_zero", False, source="qt_close", amount=0),
    Bar("eastmoney_amount_zero", False, source="eastmoney_kline", amount=0),
    Bar("akshare_amount_zero", False, source="akshare", amount=0),
    Bar("zero_high", False, high=0),
    Bar("zero_open", False, opening=0),
    Bar("zero_low", False, low=0),
    Bar("negative_open", False, opening=-1),
    Bar("negative_low", False, low=-1),
    Bar("rounded_below_unit", True, amount=0, volume=79, high=1.2499),
    Bar("rounded_equal_unit", False, amount=0, volume=79, high=1.25),
    Bar("rounded_over_unit", False, amount=0, volume=79, high=1.2501),
    Bar("quote_below_unit", True, amount=0, volume=79, high=1.2499, source="qt_close"),
    Bar("quote_equal_unit", False, amount=0, volume=79, high=1.25, source="qt_close"),
    Bar("other_source_small", False, amount=0, volume=1, source="akshare"),
    Bar("sparse_small", True, amount=0, volume=1, high=None, low=None, opening=None),
    Bar("positive_exact", True, amount=1, volume=1, high=None, low=None),
    Bar("large_volume", False, amount=0, volume=2147483647),
)
CODES = [str(160110 + i) for i in range(len(BARS))]
PROJECTIONS = ("list", "batch", "detail", "chart", "data", "data_batch")


def install_bars(box, day=None):
    def sql_number(n):
        return "NULL" if n is None else str(n)

    sql = ["BEGIN;"]
    period = f" AND trade_date='{day}'" if day else ""
    for code, bar in zip(CODES, BARS):
        sql.append(f"""UPDATE fund_daily SET close=1.10,nav=1,nav_date=trade_date,
          nav_type='confirmed',suspension_status='trading',data_source='{bar.source}',
          open={sql_number(bar.opening)},high={sql_number(bar.high)},low={sql_number(bar.low)},
          volume={sql_number(bar.volume)},amount={sql_number(bar.amount)}
          WHERE code='{code}'{period};""")
    box.sql("\n".join(sql + ["COMMIT;"]))


def get(api, path):
    response = api.request(path)
    if response.status != 200:
        raise AssertionError(f"public replay returned HTTP {response.status}")
    return ok(response.json())


def daily_projections():
    """Set the same shape on every prior date to avoid a valid older fallback."""
    with local_market(port=28106, worker_tables=False) as api:
        install_bars(api.box)
        ids = ",".join(CODES)
        history = f"from_date={MON}&to_date={TUE}&fields=close,premium_rate,volume,amount"
        board = {r["code"]: r for r in get(api, list_path("lof"))}
        batch = {r["code"]: r for r in get(api, ROOT + "/batch?codes=" + ids)}
        data = {}
        for offset in range(0, len(CODES), 20):
            subset = ",".join(CODES[offset:offset+20])
            rows = get(api, "/api/v1/data/batch?codes=" + subset + "&" + history)
            data.update({(r["code"], r["trade_date"]): r for r in rows})
        found = {}
        for code, bar in zip(CODES, BARS):
            detail = get(api, ROOT + "/" + code)
            point = get(api, ROOT + "/" + code + "/chart?days=7")[-1]
            single = get(api, "/api/v1/data/fund/" + code + "?" + history)[-1]
            if point["date"] != TUE or single["trade_date"] != TUE:
                raise AssertionError("daily projection shifted the requested date")
            rows = (board[code], batch[code], detail, point, single, data[code, TUE])
            if bar.valid and bar.amount in (0, None):
                if any(row.get("amount") is not None for row in rows):
                    raise AssertionError(f"unmeasured turnover was reported for {bar.label}")
            found[bar.label] = {
                key: [float(row[field]) if row.get(field) is not None else None
                      for field in ("close" if key in ("data", "data_batch") else "price", "premium_rate")]
                for key, row in zip(PROJECTIONS, rows)
            }
        return found


def archive_projection(executable, *, closing=False, gate=False):
    """The conflicting history must stay out of a price receipt without losing the denominator."""
    with Sandbox() as db:
        configure(db)
        # A tiny all-anomaly roster correctly fails the global 95% check.
        # Ordinary controls keep the denominator representative, so the actual
        # commit and data readback also exercise each individual evidence decision.
        controls = [] if gate else [str(510000+i) for i in range(820)]
        symbols = SYMBOLS if closing else CODES
        labels = list(QUOTES) if closing else [b.label for b in BARS]
        roster = symbols + controls
        seed(db, TUE, n=len(roster), zero_count=0, witnessed=0, ordered_codes=roster)
        if closing:
            closing_inputs(db, roster, served=False)
        else:
            install_bars(db, TUE)
        packet = db.home / "daily-bars.json"
        packet.write_text(json.dumps({"trade_date": TUE, "batch_id": "shape-control"}), encoding="utf8")
        packet.chmod(0o644)
        args = [Path(executable).resolve(strict=True), "--day", TUE, "--batch-file", packet]
        preview = json.loads(db.run(args, env=db.runtime()).stdout)
        written = db.run(args + ["--apply", "--expect", preview["fingerprint"]],
                         env=db.runtime(), check=False)
        if written.returncode not in (0, 3):
            match = re.search(r"(?m)^database error \(([0-9A-Z]{5})\)\s*$", written.stderr)
            state = match.group(1) if match else "unexpected"
            pending = db.sql("SELECT count(*) FROM jkc_archive_revision", user="qa_worker")
            written_rows = db.sql("SELECT count(*) FROM fund_daily WHERE fetch_batch_id='shape-control'",
                                  user="qa_worker")
            raise AssertionError(f"archive rejected the control dataset: {state}, "
                                 f"revisions={pending}, rows={written_rows}")
        receipt = json.loads(written.stdout)
        if set(receipt["expected_codes"]) != set(roster) or receipt["zero_codes"]:
            raise AssertionError("archive lost a symbol or substituted a zero")
        saved = set(receipt["codes"])
        if set(receipt["missing_codes"]) != set(roster) - saved:
            raise AssertionError("unreported evidence gaps")
        if gate:
            if (not 0 < preview["price_saved"] * 100 < preview["expected"] * 95
                    or saved or receipt.get("verified") or receipt["price_saved"]):
                raise AssertionError("insufficient coverage must not acknowledge candidate prices")
        else:
            if not set(controls).issubset(saved) or not receipt.get("verified"):
                raise AssertionError("ordinary controls or 95 percent gate failed")
            if saved != set(preview["codes"]) or receipt["price_saved"] != len(saved):
                raise AssertionError("archive acknowledgement does not match preview")
        actual = db.sql(f"""SELECT code FROM fund_daily WHERE trade_date='{TUE}'
                         AND fetch_batch_id='shape-control' ORDER BY code""", user="qa_worker")
        if set(actual.splitlines()) != saved:
            raise AssertionError("archive receipt differs from committed data")
        if not gate:
            expected = (("old_small", "coarse_small", "unmeasured") if closing else
                        ("rounded_below_unit", "quote_below_unit", "old_no_amount"))
            for label in expected:
                code = symbols[labels.index(label)]
                missing = closing or label == "old_no_amount"
                value = db.sql(f"""SELECT coalesce(amount::text,'unknown') FROM fund_daily
                    WHERE trade_date='{TUE}' AND code='{code}'""", user="qa_worker")
                if value != ("unknown" if missing else "0.00"):
                    raise AssertionError(f"turnover provenance changed for {label}")
        return {label: code in saved for code, label in zip(symbols, labels)}

# One bad observation may not change the answer for another symbol. The last
# two cases also test the precedence of dated history versus a closing batch.
QUOTES = {
    "ordinary": (True, {}),
    "unmeasured": (True, {"realtime_amount": None, "amount_source": "missing"}),
    "coarse_small": (True, {"volume": 79, "high": 1.2499, "realtime_amount": None,
                             "amount_source": "qt_37_rounded_zero"}),
    "old_small": (True, {"volume": 79, "high": 1.2499, "realtime_amount": 0}),
    "negative_amount": (False, {"realtime_amount": -1}),
    "unpriced_zero": (False, {"volume": 0, "realtime_amount": 0,
                              "suspension_status": "unknown", "is_suspended": None}),
    "no_volume": (False, {"volume": None, "realtime_amount": 0}),
    "fractional_lots": (False, {"volume": 3.5}),
    "non_numeric_lots": (False, {"volume": "100"}),
    "high_too_low": (False, {"high": 1.09}),
    "open_too_low": (False, {"open": .98}),
    "low_too_high": (False, {"low": 1.11}),
    "zero_with_positive_amount": (False, {"volume": 0, "realtime_amount": 1}),
    "impossible_rounded_zero": (False, {"realtime_amount": 0}),
    "coarse_at_unit": (False, {"volume": 79, "high": 1.25, "realtime_amount": None,
                                "amount_source": "qt_37_rounded_zero"}),
    "measured_zero": (False, {"volume": 1, "realtime_amount": 0,
                              "amount_source": "qt_35_cny"}),
    "unmeasured_exact": (False, {"amount_source": "qt_35_cny", "realtime_amount": None}),
    "dishonest_missing": (False, {"amount_source": "missing", "realtime_amount": 1}),
    "damaged_quote_valid_daily": (True, {"realtime_amount": -1}),
    "valid_quote_damaged_daily": (False, {}),
}
SYMBOLS = [str(160210 + i) for i in range(len(QUOTES))]


def closing_inputs(db, universe, *, served):
    idle = SYMBOLS[list(QUOTES).index("unpriced_zero")]
    from release_fixture import CLOSE_BATCH, release_close
    snap = bundle(TUE, universe, [idle], CLOSE_BATCH if served else "q1")
    snap["meta"]["tradable_active"] = len(universe) - 1
    sql = ["BEGIN;"]
    for code, (label, (_, fields)) in zip(SYMBOLS, QUOTES.items()):
        q = snap["quotes"][code]
        q.update(realtime_price=1.1, volume=1200, realtime_amount=132000,
                 open=1.05, low=1, high=1.12, suspension_status="trading", is_suspended=False)
        q.update(fields)
        if label in ("damaged_quote_valid_daily", "valid_quote_damaged_daily"):
            attrs = "close=1.1,volume=100,data_source='tencent_kline',amount="
            attrs += "11000" if label == "damaged_quote_valid_daily" else "-1"
        else:
            attrs = "close=NULL,volume=NULL,amount=NULL,data_source=NULL"
        sql.append(f"""UPDATE fund_daily SET nav=1,nav_date=trade_date,nav_type='confirmed',
            suspension_status='trading',{attrs} WHERE code='{code}' AND trade_date='{TUE}';""")
    db.sql("\n".join([*sql, "COMMIT;"]))
    if served:
        release_close(db, snap)
    else:
        # The independent archive CLI also works on older schemas with no reader role.
        db.sql(f"""BEGIN; DELETE FROM jkc_ingest_quote WHERE day='{TUE}';
            INSERT INTO jkc_ingest_quote(day,phase,batch_id,generated_at,quotes,meta)
            VALUES ('{TUE}','closing','q1','{TUE}T15:05:04+08:00',
            {sql_json(snap["quotes"])},{sql_json(snap["meta"])}); COMMIT;""")


def closing_projections():
    from market_http import ETF, LOF
    with local_market(port=28107, worker_tables=True) as api:
        closing_inputs(api.box, LOF + ETF, served=True)
        board = {r["code"]: r for r in get(api, list_path("lof"))}
        batch = {r["code"]: r for r in get(api, ROOT + "/batch?codes=" + ",".join(SYMBOLS))}
        seen = {}
        for code, label in zip(SYMBOLS, QUOTES):
            detail = get(api, ROOT + "/" + code)
            seen[label] = {}
            for key, item in zip(("list", "batch", "detail"), (board[code], batch[code], detail)):
                current = item.get("price_date") == TUE and not item.get("is_stale")
                price = item.get("price") if current else None
                rate = item.get("premium_rate")
                seen[label][key] = [
                    float(price) if price is not None else None,
                    float(rate) if rate is not None else None,
                ]
                if label in ("old_small", "coarse_small", "unmeasured") and item.get("amount") is not None:
                    seen[label][key].append("reported unknown turnover")
        return seen
