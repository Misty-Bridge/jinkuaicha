"""Independent nullable-price parity across list, detail, chart and data routes."""
from __future__ import annotations

from dataclasses import dataclass
import unittest
from fixtures import MON,TUE
from market_http import local_market,list_path,ROOT
from public_contract import ok


@dataclass(frozen=True)
class Shape:
    symbol: str
    source: str
    volume: int | None
    visible: bool
    price: float = 1.1
    suspended: bool = False
    older: bool = False


CASES = (
    Shape("160031", "tencent_kline", -1, False),
    Shape("160032", "qt_close", 0, False),
    Shape("160033", "qt_close", None, False),
    Shape("160034", " QT_CLOSE ", None, False),
    Shape("160035", "Qt_Close", None, False),
    Shape("160036", "akshare_hfq", 120, False),
    Shape("160037", "tencent_kline", None, True),
    Shape("160038", "qt_close", 120, True),
    Shape("160039", "tencent_kline", 120, False, suspended=True, older=True),
    Shape("160040", "tencent_kline", 120, True, older=True),
    Shape("160041", "tencent_kline", 120, False, price=0),
    Shape("160042", "tencent_kline", 120, False, price=-1),
    Shape("160043", "akshare", None, True, price=1),
    Shape("160044", " FALLBACK ", 120, False),
    Shape("160045", "qt_close", -120, False),
    Shape("160046", "qt_close", 120, False, suspended=True),
)


def set_prices(box):
    rows = []
    for case in CASES:
        volume = str(case.volume) if case.volume is not None else "NULL"
        state = "suspended" if case.suspended else "trading"
        rows.append(f"""UPDATE fund_daily SET close={case.price}, nav=1, nav_date=trade_date,
                        nav_type='confirmed',volume={volume},suspension_status='{state}',
                        data_source='{case.source}' WHERE code='{case.symbol}';""")
        if case.older:
            rows.append(f"DELETE FROM fund_daily WHERE trade_date='{TUE}' AND code='{case.symbol}';")
    box.sql("BEGIN;\n" + "\n".join(rows) + "\nCOMMIT;")


class Shapes(unittest.TestCase):
    def test_price_and_rate_match_across_projections(self):
        with local_market(port=28098, worker_tables=False) as api:
            set_prices(api.box)
            def get(path):
                response = api.request(path)
                self.assertEqual(response.status, 200)
                return ok(response.json())

            ids = ",".join(case.symbol for case in CASES)
            whole = {r["code"]:r for r in get(list_path("lof"))}
            batch = {r["code"]:r for r in get(ROOT+"/batch?codes="+ids)}
            history = f"from_date={MON}&to_date={TUE}&fields=close,premium_rate,volume"
            bulk = {(r["code"],r["trade_date"]):r
                    for r in get("/api/v1/data/batch?codes="+ids+"&"+history)}
            for case in CASES:
                with self.subTest(symbol=case.symbol):
                    code = case.symbol
                    expected = case.price if case.visible else None
                    rate = round((expected-1)*100,4) if expected else None
                    premium = None if case.older else rate
                    detail = get(ROOT+"/"+code)
                    recent = [whole[code],batch[code],detail]
                    self.assertEqual([x["price"] for x in recent], [expected]*3)
                    self.assertEqual([x["premium_rate"] for x in recent], [premium]*3)
                    if case.older and case.visible:
                        self.assertTrue(all(x["price_date"]==MON and x["is_stale"] for x in recent))
                    day = MON if case.older else TUE
                    point = get(ROOT+"/"+code+"/chart?days=7")[-1]
                    raw = get("/api/v1/data/fund/"+code+"?"+history)[-1]
                    joined = bulk[code,day]
                    self.assertEqual((point["date"],raw["trade_date"]),(day,day))
                    self.assertEqual([point["price"],raw["close"],joined["close"]],[expected]*3)
                    self.assertEqual([p["premium_rate"] for p in (point,raw,joined)],[rate]*3)
                    if case.volume is not None and case.volume < 0:
                        self.assertIsNone(raw["volume"])
                        self.assertIsNone(joined["volume"])


if __name__=="__main__":
    unittest.main()
