"""Replay two trading days with real C++ queue and synthetic, deterministic feeds."""
import os
from pathlib import Path
import unittest
from fixtures import MON, TUE, seed
from worker_acl import worker_cluster
from isolation import Sandbox


class Realtime(unittest.TestCase):
    def test_market_boundaries(self):
        for day, n in [(MON,2119), (TUE,2125)]:
            with self.subTest(day=day), Sandbox() as db:
                worker_cluster(self, db)
                seed(db, day, n=n, zero_count=0, witnessed=0)
                db.sql("TRUNCATE jkc_ingest_quote, jkc_ingest_roster")
                run = db.run([Path(os.environ["JKC_TEST_QUOTES"]).resolve(strict=True),day],
                             env=db.runtime(), check=False, timeout=60)
                print(run.stdout,flush=True)
                self.assertEqual(run.returncode, 0, run.stderr[:240])
                for phase in ("intraday","closing"):
                    meta = db.scalar(f"SELECT meta FROM jkc_ingest_quote WHERE phase='{phase}'")
                    self.assertEqual((meta["count"], meta["expected"], meta["trade_date"]), (n,n,day))
                self.assertEqual(meta["source_time"], day+"T15:04:59+08:00")
                self.assertEqual(db.sql(f"""SELECT count(*) FROM jkc_ingest_quote q,
                  LATERAL jsonb_each(q.quotes) t(key,value) WHERE q.phase='closing'
                    AND t.key=t.value->>'code' AND t.value->>'batch_id'=q.batch_id
                    AND (t.value->>'volume')::numeric=100
                    AND (t.value->>'realtime_amount')::numeric=10200"""),str(n))


                # The accepted generation must point at the same retained wire bytes.
                parts = meta["original"]["parts"]
                self.assertGreater(len(parts), 0)
                self.assertEqual(meta["raw_retained"], len(parts))
                self.assertEqual(meta["raw_skipped"], 0)
                self.assertTrue(all(p["retained"] for p in parts))
                self.assertEqual(db.sql("""
                   SELECT count(*) FROM jkc_ingest_quote q
                   CROSS JOIN LATERAL jsonb_array_elements(q.meta->'original'->'parts') p
                   JOIN jkc_ingest_original o ON o.day=q.day AND o.sha256=p->>'sha256'
                     AND o.source=q.meta->'original'->>'source'
                     AND o.source_version=q.meta->'original'->>'source_version'
                     AND o.captured_at=(p->>'captured_at')::timestamptz
                     AND octet_length(o.body)=(p->>'bytes')::int
                     AND encode(sha256(o.body),'hex')=o.sha256
                   WHERE q.phase='closing'
                """, user="qa_worker"), str(len(parts)))

    def test_missing_original_insert_cannot_publish_close(self):
        # Same worker SQL as the successful journey, minus a single required action.
        with Sandbox() as db:
            worker_cluster(self, db)
            seed(db, MON, n=2119, zero_count=0, witnessed=0)
            db.sql("""
                TRUNCATE jkc_ingest_quote, jkc_ingest_roster;
                REVOKE INSERT ON jkc_ingest_original FROM qa_worker;
            """)
            run = db.run([Path(os.environ["JKC_TEST_QUOTES"]).resolve(strict=True), MON],
                         env=db.runtime(), check=False, timeout=60)
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("42501", run.stderr)
            self.assertIn("t=54020 valid=901 active=2119 state=failed", run.stdout)
            self.assertEqual(db.sql("""
                SELECT (SELECT count(*) FROM jkc_ingest_quote WHERE phase='intraday'),
                       (SELECT count(*) FROM jkc_ingest_quote WHERE phase='closing'),
                       (SELECT count(*) FROM jkc_ingest_original WHERE source='tencent_quote')
            """, user="qa_worker"), "1|0|0")


if __name__ == "__main__":
    unittest.main(verbosity=2)
