"""Least-privilege archive intake on real PG. No owner connections in the worker."""
from __future__ import annotations
import os
from pathlib import Path
import unittest

from fixtures import MON,seed,configure
from isolation import Sandbox


class ClaimRights(unittest.TestCase):
    def run_gap(self, scenario):
        binary = Path(os.environ["JKC_TEST_LEASE"]).resolve(strict=True)
        with Sandbox() as box:
            configure(box)
            box.schema("ingest/worker.sql")
            seed(box, n=20, witnessed=0)
            box.sql(f"""
                GRANT SELECT ON jkc_ingest_cutover TO qa_worker;
                GRANT UPDATE (available_at) ON jkc_ingest_fact,jkc_ingest_observation TO qa_worker;
                GRANT INSERT ON jkc_ingest_observation TO qa_worker;
                GRANT INSERT,UPDATE ON jkc_ingest_job,jkc_ingest_issue,
                    jkc_ingest_attempt,jkc_ingest_recheck TO qa_worker;
                INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget,state,attempt,lease_until)
                    VALUES('archive','{MON}',30600,'2024-12-24T08:30:00+08:00',
                           '2024-12-25T00:00:00+08:00',3,'running',1,'2024-12-24T08:31:00+08:00');
            """)

            def run(mode="recheck"):
                box.run([binary, mode], env=box.runtime(), check=True)

            def state():
                return box.sql("SELECT state,attempt,budget FROM jkc_ingest_job WHERE kind='archive'")

            def orphan():
                box.sql(f"""INSERT INTO jkc_ingest_recheck(day,code,reason,detected_at)
                    VALUES ('{MON}','501099','inflight_daily:jkc-999-1',now()-interval '9 days')""")
                return box.sql("SELECT to_jsonb(r) FROM jkc_ingest_recheck r WHERE code='501099'")

            # Model a 19/20 snapshot. A matching daily observation and bar
            # commit before the snapshot's partial receipt is persisted.
            if scenario != "orphan":
                run("bar")
            box.sql("""
                INSERT INTO jkc_archive_revision(trade_date,revision,batch_id,request_hash,
                        evidence_hash,state,expected,price_saved,saved,receipt)
                    SELECT day,1,'jkc-'||id||'-1',repeat('c',64),repeat('d',64),'partial',
                           20,19,19,'{"candidate_missing":["160009"]}' FROM jkc_ingest_job;
                UPDATE jkc_ingest_job SET state='partial',lease_until=NULL;
            """)
            ledger = "SELECT to_jsonb(r) FROM jkc_archive_revision r"
            receipt = box.sql(ledger)
            if scenario == "orphan":
                mark = orphan()
                for _ in range(3):
                    run()
                self.assertEqual(state(), "partial|1|3")
            else:
                run("early")
                pending = """SELECT count(*) FROM jkc_ingest_recheck
                             WHERE code='160009' AND reason='daily' AND claimed_at IS NULL"""
                self.assertEqual(box.sql(pending), "1")
                self.assertEqual(state(), "partial|1|3")
                if scenario == "stale":
                    box.sql("UPDATE fund_daily SET volume=58 WHERE code='160009' AND volume=57")
                    for _ in range(3):
                        run()
                    self.assertEqual(state(), "partial|1|3")
                    box.sql("UPDATE fund_daily SET volume=57 WHERE code='160009' AND volume=58")
                mark = orphan() if scenario == "consume" else None
                run()
                self.assertEqual(state(), "retry|1|3")
                self.assertEqual(box.sql(pending), "0")
                if mark is None:
                    mark = orphan()
                run("claim_retry")
                self.assertEqual(state(), "running|2|3")
                box.sql("UPDATE jkc_ingest_job SET state='partial',lease_until=NULL")
                run()
                self.assertEqual(state(), "partial|2|3")
            self.assertEqual(box.sql(ledger), receipt)
            self.assertEqual(box.sql("SELECT to_jsonb(r) FROM jkc_ingest_recheck r WHERE code='501099'"), mark)

    def test_orphan_marker_cannot_arm_partial(self):
        self.run_gap("orphan")

    def test_pending_daily_requires_matching_volume_at_release(self):
        self.run_gap("stale")

    def test_arming_does_not_consume_orphan_marker(self):
        self.run_gap("consume")

    def test_claim_does_not_consume_orphan_marker(self):
        self.run_gap("claim")

    def test_daily_gap_rearms_once_at_next_morning_on_a_trading_origin(self):
        binary = Path(os.environ["JKC_TEST_LEASE"]).resolve(strict=True)
        with Sandbox() as box:
            configure(box)
            box.schema("ingest/worker.sql")
            seed(box, n=3, witnessed=0, legacy=True)
            # A consumed signal predates the manual ledger. Newer daily evidence
            # must match both price and volume before that signal can reopen.
            box.sql(f"""
              GRANT SELECT ON jkc_ingest_cutover TO qa_worker;
              GRANT UPDATE (available_at) ON jkc_ingest_fact,jkc_ingest_observation TO qa_worker;
              GRANT INSERT,UPDATE ON jkc_ingest_job,jkc_ingest_issue,jkc_ingest_recheck TO qa_worker;
              INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget,state,attempt)
                VALUES('archive','{MON}',30600,'2024-12-24T08:30:00+08:00',
                       '2024-12-25T00:00:00+08:00',3,'manual',3);
              UPDATE archive_daily SET updated_at='{MON}T16:10:00+08:00';
              INSERT INTO jkc_ingest_recheck(day,code,reason,detected_at,claimed_at)
                SELECT trade_date,'501001','daily',updated_at-interval '2 minutes',updated_at-interval '1 minute'
                FROM archive_daily;
              UPDATE fund_daily SET close=1.02,volume=100,amount=10200,
                updated_at='{MON}T16:20:00+08:00',data_source='tencent_kline'
                WHERE trade_date='{MON}' AND code='501001';
            """)
            ledger = "SELECT to_jsonb(a) FROM archive_daily a"
            before = box.sql(ledger)
            self.assertTrue(before)

            def check(mode, expected):
                box.run([binary, mode], env=box.runtime(), check=True)
                self.assertEqual(box.sql("""SELECT state,attempt,budget,claimed_at IS NOT NULL
                    FROM jkc_ingest_job JOIN jkc_ingest_recheck USING(day)"""), expected)
                self.assertEqual(box.sql(ledger), before)
                self.assertEqual(box.sql("SELECT count(*) FROM jkc_archive_revision"), "0")

            check("recheck", "manual|3|3|t")
            box.sql(f"""
              INSERT INTO jkc_ingest_observation(day,code,market,source,unit,taken_at,first_seen_at,sha256,sample)
                VALUES('{MON}','501001','SH','tencent_kline','lot',
                       '{MON}T16:15:00+08:00','{MON}T16:16:00+08:00',
                       repeat('a',64),'{{"rows":[["{MON}",1,1.02,1.02,1,100]]}}');
            """)
            check("early", "manual|3|3|f")
            box.sql(f"UPDATE trade_calendar SET is_trading=false WHERE trade_date='{MON}'")
            check("recheck", "manual|3|3|f")
            # The release day itself need not be open.
            box.sql(f"UPDATE trade_calendar SET is_trading=(trade_date='{MON}')")
            check("recheck", "retry|3|4|t")
            # Simulate a second terminal result with no newer evidence.
            box.sql("UPDATE jkc_ingest_job SET state='manual'")
            check("recheck", "manual|3|4|t")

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
