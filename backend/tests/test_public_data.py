"""Public assets, raw time series, batch and local favorites contract on a private PG."""
import json
import unittest
from fixtures import TUE,MON
from market_http import LOF,ETF,local_market
from public_contract import ok


class PublicData(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        local=local_market()
        cls.api=local.__enter__()
        cls.addClassCleanup(local.__exit__,None,None,None)
        cls.api.box.sql(f"""
          INSERT INTO asset_master(code,name,asset_type,market)
          VALUES ('600001','合成标的一','stock','SH'),('600002','合成标的二','stock','SH'),
                 ('INDEX.QA','合成指数','index',NULL);
          INSERT INTO asset_daily(code,trade_date,close,change_pct,volume,amount)
          VALUES ('600001','{MON}',1.0,0,100,10000),
                 ('600001','{TUE}',1.1,10,100,11000),
                 ('600001',current_date+1,2.0,81.8,200,40000),
                 ('600002','{MON}',-1,NULL,NULL,NULL);
          INSERT INTO fund_asset_map(fund_code,asset_code,report_date,weight) VALUES
            ('160001','600001','2024-09-30',6.4),
            ('160002','600001','2024-06-30',7.8),
            ('160002','600002','2024-09-30',4.1),
            ('160003','600001','2024-06-30',3.7),
            ('160004','600001',current_date+3,5.2);
          INSERT INTO fund_holdings(code,quarter,report_date,holdings)
            VALUES ('160003','2024Q3','2024-09-30','[]');
        """)

    def get(self,path,status=200,body=None):
        kw={} if body is None else dict(method="POST",body=json.dumps(body).encode(),
                                        headers={"Content-Type":"application/json"})
        r=self.api.request("/api/v1/"+path,**kw)
        self.assertEqual((r.status,r.headers.get("cache-control")),(status,"no-store"),path[:90])
        doc=r.json()
        if status>=400:
            self.assertNotEqual(doc.get("code"),0)
            return
        ok(doc)
        return doc

    def test_assets_and_latest_constituents(self):
        first=self.get("assets?page=1&size=1&asset_type=stock")
        self.assertEqual(first["meta"]["total"],2)
        self.assertEqual([row["code"] for row in first["data"]],["600001"])
        second=self.get("assets?page=2&size=1&asset_type=stock")
        self.assertEqual([row["code"] for row in second["data"]],["600002"])
        self.assertEqual(self.get("assets?search=INDEX")["data"][0]["code"],"INDEX.QA")
        self.assertEqual(self.get("assets/600001")["data"]["name"],"合成标的一")
        self.assertEqual([r["fund_code"] for r in self.get("assets/600001/funds")["data"]],["160001"])
        self.assertEqual(self.get("assets/INDEX.QA/funds")["data"],[])
        self.get("assets/600004",404)

    def test_positive_asset_chart_ignores_future_record(self):
        chart=self.get("assets/600001/chart?days=7")["data"]
        self.assertEqual([(r["date"],r["close"]) for r in chart],[(MON,1),(TUE,1.1)])
        self.assertIsNone(self.get("assets/600002/chart")["data"][0]["close"])
        asset=self.get(f"data/asset/600001?from_date={MON}&to_date={TUE}&fields=close,volume")
        self.assertEqual(asset["data"],[dict(trade_date=MON,close=1,volume=100),
                                        dict(trade_date=TUE,close=1.1,volume=100)])

    def test_market_data_fields_default_window_and_limit(self):
        fund=self.get(f"data/fund/160003?from_date={MON}&to_date={TUE}&fields=close,nav,premium_rate,nav_date,other")
        self.assertEqual(fund["meta"]["ignored_fields"],["other"])
        self.assertEqual([r["trade_date"] for r in fund["data"]],[MON,TUE])
        self.assertEqual(fund["data"][-1]["premium_rate"],-1.24)
        self.assertEqual(fund["data"][-1]["nav_date"],MON)
        capped=self.get(f"data/fund/160003?from_date={MON}&to_date={TUE}&limit=1")
        self.assertEqual(capped["meta"]["count"],1)
        self.assertEqual(capped["data"][0]["trade_date"],MON)
        self.assertEqual(self.get("data/fund/160003?from_date=2020-01-01&to_date=2020-01-05")["data"],[])

    def test_multiple_symbols_do_not_invent_zero_or_reuse_future_nav(self):
        ids=["160001","160003","160005","160006","160007","160008","160009","160010","160012","160013","160016"]
        result=self.get(f"data/batch?codes={','.join(ids)}&from_date={TUE}&to_date={TUE}&fields=close,nav,premium_rate")
        self.assertEqual(result["meta"]["count"],len(ids))
        self.assertEqual(set(result["meta"]["codes"]),set(ids))
        rows={x["code"]:x for x in result["data"]}
        self.assertEqual(set(rows),set(ids))
        self.assertEqual(rows["160001"]["premium_rate"],0)
        for code in ids[2:]:
            self.assertIsNone(rows[code]["premium_rate"],code)
        for code in ("160005","160006","160007","160009","160012","160013"):
            self.assertIsNone(rows[code]["close"],code)
        for code in ("160008","160010","160016"):
            self.assertIsNone(rows[code]["nav"],code)

    def test_subset_defaults_and_all_flags(self):
        ids=["160001","160002","160003","160007","160009","160010","160001","000001"]
        filtered=self.get("funds/query",body=dict(codes=ids))
        self.assertEqual({r["code"] for r in filtered["data"]},{"160001","160003"})
        all_flags=dict(codes=ids,show_missing_premium=True,show_suspended=True,show_unpurchasable=True)
        all_rows=self.get("funds/query",body=all_flags)
        self.assertEqual({r["code"] for r in all_rows["data"]},set(ids)-{"000001"})
        page=self.get("funds/query",body=dict(codes=LOF+ETF,page=1,size=100,sort="code",order="desc"))
        self.assertEqual(len(page["data"]),100)
        self.assertEqual(page["data"][0]["code"],"511764")
        self.assertEqual(self.get("funds/query",body=dict(codes=[LOF[-1],ETF[-1]],search=ETF[-1]))
                         ["data"][0]["code"],ETF[-1])

    def test_range_and_selection_limits(self):
        for suffix in ("assets?size=101","assets/600001/chart?days=366",
                       "data/batch?codes="+",".join(ETF[:21]),"data/fund/160001?limit=1001",
                       "data/fund/160001?from_date=2024-02-30","data/asset/600001?limit=0"):
            with self.subTest(path=suffix[:20]):
                self.get(suffix,422)
        for body in ({"codes":[]},{"codes":[160001]},{"codes":["160001"],"size":101}):
            self.get("funds/query",422,body=body)
        self.get("funds/query?page=1",422,body={"codes":["160001"]})


if __name__=="__main__":
    unittest.main(verbosity=2)
