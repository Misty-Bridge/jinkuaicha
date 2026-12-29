"""Crash/reclaim, atomic publish and task settlement on an isolated PostgreSQL."""
from __future__ import annotations
import json
import os
from pathlib import Path
import unittest

from fixtures import MON,configure,seed
from isolation import Sandbox


class Lease(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.program=Path(os.environ["JKC_TEST_LEASE"]).resolve(strict=True)
        cls.db=Sandbox().__enter__()
        cls.addClassCleanup(cls.db.__exit__,None,None,None)
        configure(cls.db)
        cls.db.sql("""
            GRANT INSERT,UPDATE ON jkc_ingest_job,jkc_ingest_attempt,jkc_ingest_issue TO qa_worker;
            -- Queue::claim marks only recheck signals that this worker has already seen.
            GRANT UPDATE (claimed_at) ON jkc_ingest_recheck TO qa_worker;
            CREATE SEQUENCE qa_observed;
            GRANT USAGE ON ALL SEQUENCES IN SCHEMA public TO qa_worker;
            CREATE FUNCTION qa_interrupt() RETURNS trigger LANGUAGE plpgsql AS $$
            BEGIN
              IF OLD.state='running' AND NEW.state='complete' AND OLD.attempt=1 THEN
                 IF (SELECT count(*) FROM jkc_archive_revision WHERE batch_id='jkc-1-1')=1
                   AND (SELECT count(*) FROM fund_daily WHERE fetch_batch_id='jkc-1-1')=20 THEN
                     -- Sequences are not rolled back. Proves execution reached the final receipt.
                     PERFORM nextval('qa_observed');
                     RAISE EXCEPTION 'test receipt interruption';
                 END IF;
                 RAISE EXCEPTION 'unexpected write order';
              END IF;
              RETURN NEW;
            END $$;
        """)

    def run_case(self,mode):
        seed(self.db)
        self.db.sql(f"""DROP TRIGGER IF EXISTS qa_stop ON jkc_ingest_attempt;
          TRUNCATE jkc_ingest_job,jkc_ingest_attempt,jkc_ingest_issue RESTART IDENTITY;
          INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
          VALUES('archive','{MON}',30600,'2024-12-24T08:30:00+08:00','2024-12-25T00:00:00+08:00',4);""")
        if mode=="interrupted":
            self.db.sql("""ALTER SEQUENCE qa_observed RESTART WITH 1;
              CREATE TRIGGER qa_stop BEFORE UPDATE ON jkc_ingest_attempt
              FOR EACH ROW EXECUTE FUNCTION qa_interrupt()""")
        p=self.db.run([self.program,mode],env=self.db.runtime(),check=False)
        self.assertEqual(p.returncode,0,p.stderr[:370])
        doc=json.loads(p.stdout)
        print(mode,json.dumps(doc,sort_keys=True),flush=True)
        return doc

    def assert_restored(self,doc):
        self.assertEqual(doc["old_result"],"refused")
        before=doc["before_restore"]
        self.assertEqual(before["state"],"running")
        self.assertEqual((before["revisions"],before["published"],before["issues"]),(0,0,0))
        self.assertIsNone(before["receipt"])
        after=doc["after"]
        self.assertEqual((after["owner"],after["state"],after["revisions"],after["published"]),
                         (2,"complete",1,20))
        self.assertEqual(after["attempts"],["abandoned","complete"])
        self.assertEqual(after["batches"],[doc["new_batch"]])
        self.assertNotEqual(doc["new_batch"],doc["first"])
        self.assertEqual(after["receipt"],doc["new_batch"])
        self.assertEqual(self.db.sql("SELECT count(*) FROM fund_daily WHERE fetch_batch_id='jkc-1-1'"),"0")

    def test_reclaimed_worker_never_publishes(self):
        doc=self.run_case("reclaim")
        self.assertEqual(doc["before_restore"]["owner"],2)
        self.assert_restored(doc)

    def test_claim_skips_locked_worker_and_timeout_rolls_back(self):
        doc=self.run_case("stalled")
        self.assertTrue(doc["reached_daily"])
        self.assertFalse(doc["reclaimed_while_locked"])
        self.assertEqual(doc["before_restore"]["owner"],1)
        self.assert_restored(doc)

    def test_crash_at_queue_receipt_rolls_back_day_and_revision(self):
        doc=self.run_case("interrupted")
        self.assertEqual(self.db.sql("SELECT is_called FROM qa_observed"),"t")
        self.assertEqual(doc["before_restore"]["owner"],1)
        self.assert_restored(doc)

    def test_success_survives_restart_without_second_publication(self):
        doc=self.run_case("done")
        self.assertEqual(doc["old_result"],"complete")
        self.assertFalse(doc["reclaimed"])
        self.assertEqual(doc["before_restart"],doc["after"])
        self.assertEqual(doc["after"]["batches"],[doc["first"]])
        self.assertEqual(doc["after"]["receipt"],doc["first"])
        self.assertEqual(doc["after"]["attempts"],["complete"])
        self.assertEqual((doc["after"]["published"],doc["after"]["revisions"]),(20,1))


if __name__=="__main__":
    unittest.main(verbosity=2)
