"""Client compatibility and failure containment using real HTTP and PG, synthetic inputs."""
from __future__ import annotations
from concurrent.futures import ThreadPoolExecutor
import time
import unittest

from fixtures import MON,TUE
from market_http import (ROOT,ORIGINS,LOF,ETF,accepted_close,list_path,local_market,seed_http)
from public_contract import board,chart,detail,ok


class PublicHTTP(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        ctx=local_market()
        cls.api=ctx.__enter__()
        cls.addClassCleanup(ctx.__exit__,None,None,None)

    def call(self,path,expect=200,**kw):
        r=self.api.request(path,**kw)
        self.assertEqual(r.status,expect,path)
        doc=r.json()
        self.assertEqual(r.headers.get("cache-control"),"no-store")
        self.assertNotIn("set-cookie",r.headers)
        self.assertNotIn("location",r.headers)
        if expect>=400:
            self.assertNotEqual(doc.get("code"),0)
            self.assertNotIn(b"qa_reader",r.body)
            self.assertNotIn(b"SQLSTATE",r.body)
        return doc

    def test_origins_and_disabled_routes(self):
        for origin in ORIGINS:
            page=self.api.request(list_path("lof"),headers={"Origin":origin})
            self.assertEqual(page.status,200)
            self.assertEqual(page.headers.get("access-control-allow-origin"),origin)
            self.assertIn("Origin",page.headers.get("vary",""))
            self.assertNotIn("access-control-allow-credentials",page.headers)
            for method in ("GET","PUT","DELETE"):
                preflight=self.api.request(ROOT,method="OPTIONS",headers={
                    "Origin":origin,"Access-Control-Request-Method":method,
                    "Access-Control-Request-Headers":"Authorization, Content-Type"})
                self.assertEqual(preflight.status,204)
                self.assertIn(method,preflight.headers.get("access-control-allow-methods",""))
                for name in ("authorization","content-type"):
                    self.assertIn(name,preflight.headers.get("access-control-allow-headers","").lower())
        self.call(ROOT,403,headers={"Origin":"https://unlisted.example.invalid"})
        self.call("/api/v1/admin/exec",404,method="POST")
        self.call("/api/v1/auth/login",404,method="POST")
        self.call(ROOT+"/000001",404)
        self.call(ROOT+"?filter_mode=watchlist",503)

    def test_whole_board_and_detail_agreement(self):
        for mode,symbols in (("lof",LOF),("etf",ETF)):
            doc=self.call(list_path(mode))
            snapshot=board(doc,mode)
            self.assertEqual(set(snapshot["rows"]),set(symbols))
            self.assertEqual(str(snapshot["baseline"]),TUE)
            summary=doc["meta"]["summary"]
            rates=[row["premium_rate"] for row in doc["data"] if row["premium_rate"] is not None]
            self.assertEqual((summary["flat_count"],summary["premium_count"],summary["discount_count"]),
                             (sum(r==0 for r in rates),sum(r>0 for r in rates),sum(r<0 for r in rates)))
            self.assertEqual(len(rates),len(snapshot["current"]))
            for code in symbols[:16]+symbols[-1:]:
                single=self.call(ROOT+"/"+code)
                row=detail(single,code,snapshot)
                self.assertEqual(row["meta"],single["meta"])
                self.assertEqual(row["meta"]["latest_trading_date"],TUE)
                ref=snapshot["rows"][code]
                for key in ("price","price_date","latest_nav","latest_nav_date","nav","nav_date",
                            "is_stale","premium_rate","is_suspended","can_purchase"):
                    self.assertEqual(row[key],ref[key],(code,key))

    def test_zero_reference_stale_cross_border_and_disclosure_dates(self):
        rows=board(self.call(list_path("lof")),"lof")["rows"]
        self.assertEqual(rows["160001"]["premium_rate"],0)
        self.assertEqual(rows["160002"]["premium_rate"],1.23)
        self.assertIs(rows["160002"]["can_purchase"],False)
        lagged=rows["160003"]
        self.assertEqual((lagged["price_date"],lagged["nav_date"],lagged["premium_rate"]),
                         (TUE,MON,-1.24))
        self.assertIs(lagged["nav_lagged"],True)
        self.assertIs(lagged["is_stale"],False)
        self.assertIs(rows["160007"]["is_suspended"],True)
        for code in ("160005","160006","160007","160011","160012","160013","160014"):
            row=rows[code]
            self.assertIsNone(row["price"],code)
            self.assertIsNone(row["premium_rate"],code)
            self.assertTrue(row["is_stale"],code)
        for code in ("160008","160016"):
            self.assertEqual(rows[code]["nav_date"],MON)
            self.assertEqual(rows[code]["nav"],1)
        old=rows["160009"]
        self.assertEqual((old["price_date"],old["nav_date"],old["latest_nav_date"]),(MON,MON,TUE))
        self.assertEqual(old["latest_nav"],1.4)
        self.assertIsNone(old["amount"])
        self.assertIsNone(old["premium_rate"])
        self.assertIsNone(rows["160010"]["nav"])
        self.assertIsNone(rows["160012"]["is_suspended"])
        self.assertIsNone(rows["160015"]["can_purchase"])
        self.assertIsNotNone(rows["160015"]["price"])
        self.assertIsNone(rows["160015"]["volume"])

    def test_chart_window_and_holdings(self):
        for days in (7,30,90,180,365):
            points=chart(self.call(ROOT+"/160001/chart?days="+str(days)),days)
            self.assertEqual(len(points),min(11,days))
            self.assertEqual(points[-1]["date"],TUE)
            self.assertEqual(points[-1]["premium_rate"],0)
        for code in ("160005","160006","160007","160009","160011","160012","160013","160014"):
            last=chart(self.call(f"{ROOT}/{code}/chart?days=1"),1)[-1]
            self.assertIsNone(last["price"],code)
            self.assertIsNone(last["premium_rate"],code)
        holdings=ok(self.call(ROOT+"/160001/holdings"))
        self.assertEqual(holdings["code"],"160001")
        self.assertEqual(holdings["holdings"][0]["code"],"600001")
        self.assertEqual(holdings["holdings"][0]["weight"],6.4)
        self.assertIsNone(ok(self.call(ROOT+"/160001/est_nav")))
        profit=ok(self.call(ROOT+"/160004/profit"))
        self.assertEqual((profit["capital"],profit["amount"]),(0,0))
        self.assertIn("费率",profit["reason"])

    def test_search_order_pages_rankings_and_batch(self):
        first=self.call(ROOT)
        self.assertEqual(first["meta"]["size"],50)
        self.assertEqual(first["data"][0]["code"],"511764")
        seen=[]
        for page in range(1,23):
            doc=self.call(ROOT+f"?page={page}&size=100&sort=code&order=asc")
            self.assertEqual(doc["meta"]["total"],2176)
            seen.extend(row["code"] for row in doc["data"])
        self.assertEqual(seen,LOF+ETF)
        by_name=self.call(ROOT+"?search=QDII")
        self.assertEqual([r["code"] for r in by_name["data"]],["160003"])
        last=self.call(ROOT+"?search=511764&filter_mode=etf")
        self.assertEqual([r["code"] for r in last["data"]],["511764"])
        cheap=self.call(ROOT+"?size=1&sort=premium_rate&order=asc")
        self.assertEqual(cheap["data"][0]["code"],"511763")
        batch=self.call(ROOT+"/batch?codes=160002,160001,160002,000001")
        self.assertEqual(sorted(row["code"] for row in batch["data"]),["160001","160002"])
        ranking=ok(self.call(ROOT+"/rankings"))
        self.assertGreater(len(ranking),0)
        self.assertLessEqual(len(ranking),50)
        for row in ranking:
            self.assertIsNotNone(row["premium_rate"])
            self.assertIsNot(row["can_purchase"],False)
            self.assertIsNot(row["is_suspended"],True)

    def test_client_errors(self):
        for suffix in ("?page=0","?size=3001","?size=0","?size=10&size=11",
                       "?amount_min=nan","/160001/chart?days=366","/160001/chart?days=0",
                       "/batch?codes="+",".join(LOF[:51])):
            with self.subTest(suffix=suffix[:18]):
                self.call(ROOT+suffix,422)

    def test_concurrent_readback(self):
        paths=[ROOT+"/160001",ROOT+"/511764",ROOT+"/160002/chart?days=7",ROOT+"?search=511763"]
        def read(i):
            j=i%4
            data=ok(self.call(paths[j]))
            if j<2:
                self.assertEqual(data["code"],("160001","511764")[j])
            elif j==2:
                self.assertEqual(data[-1]["premium_rate"],1.23)
            else:
                self.assertEqual([x["code"] for x in data],["511763"])
        with ThreadPoolExecutor(8) as pool:
            list(pool.map(read,range(128)))


class Recovery(unittest.TestCase):
    def test_calendar_gap_is_not_a_known_closure(self):
        with local_market(worker_tables=False) as api:
            db=api.box
            today="(transaction_timestamp() AT TIME ZONE 'Asia/Shanghai')::date"
            self.assertEqual(db.sql("SELECT max(trade_date) FROM trade_calendar WHERE is_trading"),TUE)
            self.assertEqual(db.sql(f"SELECT max(trade_date)={today} FROM trade_calendar"),"t")
            self.assertEqual(api.request("/readyz").status,200)
            self.assertEqual(api.request(ROOT).json()["meta"]["latest_trading_date"],TUE)
            for gap in (today,f"date '{TUE}'+1"):
                with self.subTest(gap=gap):
                    api.stop()
                    deleted=db.sql(f"DELETE FROM trade_calendar WHERE trade_date={gap} RETURNING is_trading")
                    self.assertEqual(deleted,"f")
                    try:
                        api.start()
                        self.assertEqual(api.request("/healthz").status,200)
                        for path in ("/readyz",ROOT,ROOT+"/160002",ROOT+"/rankings",ROOT+"/batch?codes=160002"):
                            with self.subTest(path=path):
                                reply=api.request(path)
                                self.assertEqual(reply.status,503,path)
                                self.assertEqual(reply.headers.get("cache-control"),"no-store")
                                self.assertNotIn(b"premium_rate",reply.body)
                    finally:
                        api.stop()
                        db.sql(f"INSERT INTO trade_calendar(trade_date,is_trading) VALUES ({gap},false)")
                    api.start()
                    self.assertEqual(api.request("/readyz").status,200)
                    self.assertEqual(api.request(ROOT).json()["meta"]["latest_trading_date"],TUE)

    def test_publication_requires_the_current_successful_attempt(self):
        with local_market() as api:
            db = api.box
            accepted_close(db)
            attacks = [
                "DELETE FROM jkc_ingest_cutover",
                "UPDATE jkc_ingest_cutover SET packet_sha256=repeat('d',64)",
                "UPDATE jkc_ingest_cutover SET imported_at=expires_at",
                "UPDATE jkc_ingest_job SET attempt=2",
                "UPDATE jkc_ingest_job SET state='retained'",
                "UPDATE jkc_ingest_attempt SET state='failed'",
                "UPDATE jkc_ingest_attempt SET finished_at=NULL",
                "UPDATE jkc_ingest_attempt SET result='{}'",
                "UPDATE jkc_ingest_quote SET published_at=generated_at-interval '1s'",
                "UPDATE jkc_ingest_job SET result=result-'writer_epoch'; "
                "UPDATE jkc_ingest_attempt SET result=result-'writer_epoch'",
            ]
            for mutation in attacks:
                with self.subTest(mutation=mutation):
                    response = db.sql("BEGIN; " + mutation + "; "
                                      "SELECT count(*) FROM public.jkc_market_release; ROLLBACK;")
                    self.assertEqual(response, "0")
            db.sql("DELETE FROM jkc_ingest_cutover")
            for path in (list_path("lof"), ROOT+"/160009", ROOT+"/batch?codes=160009"):
                document = api.request(path).json()
                self.assertIsNone(document["meta"]["batch_id"])
                self.assertIsNone(document["meta"]["source_time"])
                data = document["data"]
                row = data if isinstance(data, dict) else next(r for r in data if r["code"] == "160009")
                self.assertTrue(row["is_stale"])
                self.assertIsNone(row["price_time"])
                self.assertIsNone(row["premium_rate"])

    def test_unready_then_quote_then_loss_and_recovery(self):
        with local_market(with_data=False) as api:
            db=api.box
            self.assertEqual(api.request("/healthz").status,200)
            for path in ("/readyz","/api/v1/health",list_path("lof")):
                r=api.request(path)
                self.assertEqual(r.status,503)
                self.assertNotEqual(r.json().get("code"),0)
            seed_http(db)
            accepted_close(db)
            self.assertEqual(api.request("/readyz").status,200)
            doc=api.request(list_path("lof")).json()
            snap=board(doc,"lof")
            self.assertIsNotNone(snap["source"])
            row=snap["rows"]["160009"]
            self.assertEqual((row["price_date"],row["price"],row["nav"]),(TUE,1.02,1.4))
            self.assertIsNotNone(row["price_time"])
            self.assertIsNone(snap["rows"]["160012"]["premium_rate"])
            db.stop_pg()
            try:
                time.sleep(2.15)
                self.assertEqual(api.request("/healthz").status,200)
                for path in ("/readyz",list_path("etf")):
                    response=api.request(path)
                    self.assertEqual(response.status,503)
                    self.assertNotIn("data",response.json())
            finally:
                db.start_pg()
            end=time.monotonic()+5
            while time.monotonic()<end and api.request("/readyz").status!=200:
                time.sleep(.10)
            self.assertEqual(api.request("/readyz").status,200)
            restored=board(api.request(list_path("lof")).json(),"lof",snap)
            self.assertEqual(restored["current"],snap["current"])


if __name__=="__main__":
    unittest.main(verbosity=2)
