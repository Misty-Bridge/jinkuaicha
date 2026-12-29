"""Old PostgreSQL tables only. No migration or write privileges for the CLI."""
from __future__ import annotations
from hashlib import sha256
import json
import os
from pathlib import Path
import unittest

from fixtures import MON, TUE, before, bundle, proof, sql_json
from isolation import Sandbox


def compact(value):
    return json.dumps(value, sort_keys=True, ensure_ascii=False, separators=(",", ":"), allow_nan=False)


def receipt(day, items):
    # Same byte serialization and embedded hash as the previous Python publisher.
    doc = dict(v=1, day=day, verified=len(items), candidates=len(items)+19, evidence=items,
               stages={"requests": len(items)*5, "candidates_unverified": 19, "no_candidates": 0})
    return compact(dict(doc, sha256=sha256(compact(doc).encode()).hexdigest()))


class OldTables(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.program = Path(os.environ["JKC_TEST_ARCHIVE"]).resolve(strict=True)
        cls.db = Sandbox().__enter__()
        cls.addClassCleanup(cls.db.__exit__, None, None, None)
        cls.db.schema("storage/schema.sql")
        cls.db.sql("""
          CREATE ROLE qa_reader LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE CONNECTION LIMIT 1;
          REVOKE CREATE ON SCHEMA public FROM PUBLIC;
          GRANT USAGE ON SCHEMA public TO qa_reader;
          GRANT SELECT ON trade_calendar,fund_category,fund_info,fund_daily,archive_daily,job_log TO qa_reader;
          ALTER ROLE qa_reader SET default_transaction_read_only TO on;
          ALTER TABLE fund_daily ALTER COLUMN suspension_status SET DEFAULT 'trading';
        """)
        cls.env = cls.db.runtime("qa_reader")
        cls.env["PGOPTIONS"] += " -c default_transaction_read_only=on -c timezone=UTC"
        assert cls.db.sql("SHOW default_transaction_read_only", user="qa_reader") == "on"
        assert cls.db.sql("SELECT count(*) FROM pg_tables WHERE schemaname='public' "
                          "AND tablename LIKE 'jkc_%'") == "0"

    def stage(self, day, *, n=2126, missing=48, witnesses=2, pending=3, unknown=0):
        self.day = day
        self.symbols = [str(590000+i//2 if i % 2 == 0 else 190000+i//2) for i in range(n)]
        boundary = n-missing
        listed = self.symbols[:boundary]
        self.late = listed[boundary-pending:]
        self.zeros = self.symbols[boundary:]
        self.evidence = {c:proof(day,c,self.symbols[int(c[0]=="1")]) for c in self.zeros[:witnesses]}
        self.packet = {"trade_date":day, "batch_id":"preview-qa",
                       "close_bundle":bundle(day, self.symbols, self.zeros)}
        self.db.sql(f"""
          BEGIN;
          TRUNCATE trade_calendar,fund_category,fund_info,fund_daily,archive_daily,job_log;
          INSERT INTO trade_calendar SELECT d::date, extract(isodow FROM d)<=5
          FROM generate_series(date '{day}'-14,date '{day}'+1,'1 day') d;
          INSERT INTO fund_category
          SELECT c,CASE WHEN c LIKE '5%' THEN 'ETF' ELSE 'LOF' END
          FROM jsonb_array_elements_text({sql_json(self.symbols)}) c;
          INSERT INTO fund_info(code,name,market,listing_date,fund_type)
          SELECT code,'QA '||code,CASE WHEN left(code,1)='5' THEN 'SH' ELSE 'SZ' END,
                 date '{day}'-30, 'index' FROM fund_category
          WHERE NOT ({sql_json(self.late)} ? code::text);
          INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav,nav_date,nav_source,data_source)
          SELECT code,'{before(day)}',1,100,10000,1,'{before(day)}','lsjz','tencent_kline'
          FROM fund_category;
          INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav,nav_date,nav_source,data_source)
          SELECT c,'{day}',1.02,100,10200,1,'{day}','lsjz','tencent_kline'
          FROM jsonb_array_elements_text({sql_json(listed)}) c;
          INSERT INTO fund_daily(code,trade_date,nav,nav_date,nav_source)
          SELECT c,'{day}',1,'{day}','lsjz' FROM jsonb_array_elements_text({sql_json(self.zeros)}) c;
          UPDATE fund_daily SET suspension_status='unknown' WHERE trade_date='{day}'
                  AND {sql_json(self.zeros[:unknown])} ? code::text;
          COMMIT;
        """)
        if pending:
            old = dict(universe=n, expected=n, saved=boundary-pending, codes=listed[:-pending],
                       price_saved=boundary-pending, missing_codes=self.late+self.zeros,
                       pending_info_codes=self.late,excluded={"suspended":[],"inactive":[]})
            self.db.sql(f"""INSERT INTO archive_daily
                (trade_date,due_at,state,run_id,attempts,expected,saved,receipt)
                VALUES ('{day}',date '{day}'+interval '32 hours 30 minutes','manual','old-run',3,
                        {n},{boundary-pending},{sql_json(old)})""")
        self.log(receipt(day,self.evidence))

    def log(self, packet, status="partial", day=None):
        self.db.sql(f"""INSERT INTO job_log(job_name,status,started_at,detail)
            VALUES ('close_zero_v1','{status}','{day or self.day}T20:30:30+08:00',
                    {sql_json([packet])}->>0);""")

    def state(self):
        return self.db.sql("""SELECT md5(jsonb_agg(to_jsonb(d) ORDER BY code,trade_date)::text)
                              FROM fund_daily d;
                              SELECT to_jsonb(a) FROM archive_daily a;
                              SELECT count(*) FROM pg_tables WHERE schemaname='public'""")

    def run_cli(self, *, source=True, raw=None, refuse=False, apply=None):
        cmd = [self.program, "--day", self.day]
        if source:
            cmd.extend(["--batch-file","-"])
        if apply:
            cmd.extend(["--apply","--expect",apply])
        data = raw if raw is not None else compact(self.packet)
        result = self.db.run(cmd, text=data if source else None, env=self.env, check=False)
        if refuse:
            self.assertEqual(result.returncode,2)
            self.assertNotIn(self.symbols[0],result.stderr)
            self.assertFalse(result.stdout)
            return None
        self.assertEqual(result.returncode,0, result.stderr[:200])
        doc = json.loads(result.stdout)
        self.assertTrue(doc["preview"])
        self.assertFalse(doc["verified"])
        self.assertEqual(doc["written"],0)
        return doc

    def test_monday_existing_manual_receipt_and_late_names(self):
        self.stage(MON)
        old = self.run_cli()
        self.assertEqual([old["legacy"]["saved"],old["price_saved"],old["saved"]],[2075,2075,2077])
        self.assertEqual(set(old["pending_info"]),set(self.late))
        self.assertEqual(len(old["legacy"]["missing_codes"]),51)
        self.db.sql(f"""INSERT INTO fund_info(code,name,market)
          SELECT c,'QA '||c,CASE WHEN left(c,1)='5' THEN 'SH' ELSE 'SZ' END
          FROM jsonb_array_elements_text({sql_json(self.late)}) c""")
        before_call = self.state()
        no_close = self.run_cli(source=False)
        self.assertEqual([no_close["price_saved"],len(no_close["zero_codes"])],[2078,0])
        result = self.run_cli()
        self.assertEqual([result["expected"],result["saved"],result["price_saved"]],[2126,2080,2078])
        self.assertEqual(set(result["zero_codes"]),set(self.evidence))
        self.assertEqual(set(result["missing_codes"]),set(self.zeros)-set(self.evidence))
        self.assertEqual(set(result["pure_nav_trading"]),set(self.zeros))
        self.assertFalse(result["pending_info"])
        self.assertNotEqual(old["fingerprint"],result["fingerprint"])
        self.run_cli(refuse=True, apply=result["fingerprint"])
        self.assertEqual(before_call,self.state())

    def test_tuesday_preview_without_legacy_receipt(self):
        self.stage(TUE,missing=43,witnesses=4,pending=0,unknown=2)
        before_call = self.state()
        result = self.run_cli()
        self.assertEqual([result["state"],result["expected"],result["saved"],result["price_saved"]],
                         ["partial",2126,2087,2083])
        self.assertEqual(len(result["pure_nav_trading"]),41)
        self.assertEqual(set(result["zero_codes"]),set(self.evidence))
        self.assertEqual(len(result["missing_codes"]),39)
        self.assertEqual(before_call,self.state())

    def test_latest_invalid_evidence_is_not_replaced_from_older_success(self):
        self.stage(MON,n=40,missing=2,pending=0)
        valid = receipt(self.day,self.evidence)
        self.log("not_a_batch",day=TUE)
        self.assertEqual(self.run_cli()["state"],"complete")
        self.log(valid.replace("requests\":10","requests\":11"))
        self.assertFalse(self.run_cli()["zero_codes"])
        self.log(valid,status="success")
        self.assertFalse(self.run_cli()["zero_codes"])
        self.log(receipt(TUE,self.evidence))
        self.assertFalse(self.run_cli()["zero_codes"])
        self.log(valid)
        self.assertEqual(self.run_cli()["state"],"complete")

    def test_stdin_rejects_bad_body_or_wrong_date(self):
        self.stage(MON,n=40,missing=2,pending=0)
        before_call = self.state()
        for raw in ["", "<html></html>", "[]", compact(dict(self.packet,trade_date=TUE)),
                    compact(dict(self.packet,batch_id="x"*37)), "{"+" "*16_777_216]:
            with self.subTest(size=len(raw)):
                self.run_cli(raw=raw,refuse=True)
        self.assertEqual(self.state(),before_call)


if __name__=="__main__":
    unittest.main(verbosity=2)
