"""Least-privilege archive intake on real PG. No owner connections in the worker."""
from __future__ import annotations
import os
from pathlib import Path
import unittest

from fixtures import MON,seed,configure
from isolation import Sandbox


class ClaimRights(unittest.TestCase):
    def test_archive_claim_needs_only_claim_timestamp_on_recheck(self):
        binary=Path(os.environ["JKC_TEST_LEASE"]).resolve(strict=True)
        with Sandbox() as box:
            configure(box)
            seed(box)
            box.sql(f"""
              REVOKE SELECT ON ALL TABLES IN SCHEMA public FROM qa_worker;
              GRANT SELECT ON trade_calendar,fund_category,fund_info,fund_daily,archive_daily,
                 job_log,jkc_archive_revision,jkc_archive_authority,jkc_ingest_roster,
                 jkc_ingest_listing,jkc_ingest_quote,jkc_ingest_zero,jkc_ingest_issue,
                 jkc_ingest_attempt,jkc_ingest_job,jkc_ingest_recheck TO qa_worker;
              GRANT INSERT,UPDATE ON jkc_ingest_job,jkc_ingest_attempt,jkc_ingest_issue TO qa_worker;
              INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
                VALUES('archive','{MON}',30600,'2024-12-24T08:30:00+08:00','2024-12-25T00:00:00+08:00',4);
              INSERT INTO jkc_ingest_recheck(day,code,reason,detected_at)
                VALUES ('{MON}','501000','name','2024-12-24T08:20:00+08:00'),
                       ('2024-12-20','501000','name','2024-12-24T08:20:00+08:00');
            """)
            # Even with a signal for the day, a failed claim must leave the job ready.
            env=box.runtime()
            self.assertEqual(env["PGUSER"],"qa_worker")
            self.assertEqual(box.sql("""SELECT current_user,rolsuper,rolcreaterole,rolcreatedb,
                 (SELECT bool_or(relowner=r.oid) FROM pg_class WHERE relname IN
                   ('jkc_ingest_recheck','jkc_archive_revision','fund_daily','jkc_ingest_job'))
                 FROM pg_roles r WHERE rolname=current_user""",user="qa_worker"),"qa_worker|f|f|f|f")
            denied=box.run([binary,"done"],env=env,check=False)
            self.assertNotEqual(denied.returncode,0)
            self.assertIn("42501",denied.stderr)
            self.assertEqual(box.sql("SELECT state,attempt FROM jkc_ingest_job"),"ready|0")
            self.assertEqual(box.sql("SELECT count(*) FROM jkc_archive_revision"),"0")
            self.assertEqual(box.sql("SELECT count(*) FROM jkc_ingest_attempt"),"0")
            box.sql("GRANT UPDATE (claimed_at) ON jkc_ingest_recheck TO qa_worker")
            self.assertEqual(box.sql("""SELECT
              has_column_privilege(current_user,'jkc_ingest_recheck','claimed_at','UPDATE'),
              has_column_privilege(current_user,'jkc_ingest_recheck','detected_at','UPDATE'),
              has_table_privilege(current_user,'jkc_ingest_recheck','INSERT,DELETE,TRUNCATE'),
              has_table_privilege(current_user,'jkc_archive_authority','INSERT,UPDATE,DELETE,TRUNCATE'),
              has_table_privilege(current_user,'jkc_archive_revision','UPDATE,DELETE,TRUNCATE')""",
              user="qa_worker"),"t|f|f|f|f")
            passed=box.run([binary,"done"],env=env,check=False)
            self.assertEqual(passed.returncode,0,passed.stderr[:240])
            self.assertEqual(box.sql("""SELECT day,claimed_at IS NOT NULL FROM jkc_ingest_recheck
                         ORDER BY day"""),"2024-12-20|f\n2024-12-23|t")
            self.assertEqual(box.sql("SELECT state,attempt FROM jkc_ingest_job"),"complete|1")
            self.assertEqual(box.sql("SELECT count(*) FROM jkc_archive_revision"),"1")


if __name__=="__main__":
    unittest.main(verbosity=2)
