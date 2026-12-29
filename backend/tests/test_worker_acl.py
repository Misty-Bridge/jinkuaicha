"""Run against the exact packaged worker GRANTs, not a privileged approximation."""
from __future__ import annotations
import os
from pathlib import Path
import unittest

from isolation import Sandbox
from worker_acl import worker_cluster
from fixtures import MON,seed


class DeployedGrants(unittest.TestCase):
    def test_archive_and_ack(self):
        with Sandbox() as db:
            worker_cluster(self, db)
            seed(db)
            db.sql(f"""INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
              VALUES('archive','{MON}',30600,'2024-12-24T08:30:00+08:00','2024-12-25T00:00:00+08:00',4);
              INSERT INTO jkc_ingest_recheck(day,code,reason) VALUES ('{MON}','501000','name');""")
            r=db.run([Path(os.environ["JKC_TEST_LEASE"]).resolve(strict=True),"done"],
                     env=db.runtime(),check=False)
            self.assertEqual(r.returncode,0,r.stderr[:290])
            self.assertEqual(db.sql("""SELECT j.state,a.state,r.state,r.saved,r.expected,
                 s.claimed_at IS NOT NULL FROM jkc_ingest_job j
                  JOIN jkc_ingest_attempt a ON j.id=a.job_id AND j.attempt=a.attempt
                  JOIN jkc_archive_revision r ON r.batch_id=j.result->>'batch_id'
                  JOIN jkc_ingest_recheck s ON j.day=s.day
                 WHERE a.result->>'batch_id'=r.batch_id""",user="qa_worker"),
                 "complete|complete|complete|20|20|t")

    def test_intraday_and_close(self):
        with Sandbox() as db:
            worker_cluster(self, db)
            seed(db,MON,n=2119,zero_count=0,witnessed=0)
            db.sql("TRUNCATE jkc_ingest_quote,jkc_ingest_roster")
            r=db.run([Path(os.environ["JKC_TEST_QUOTES"]).resolve(strict=True),MON],
                     env=db.runtime(),check=False,timeout=60)
            self.assertEqual(r.returncode,0,r.stderr[:290])
            self.assertEqual(db.sql("""SELECT phase,meta->>'count' FROM jkc_ingest_quote
                         ORDER BY phase""",user="qa_worker"),"closing|2119\nintraday|2119")


if __name__=="__main__":
    unittest.main(verbosity=2)
