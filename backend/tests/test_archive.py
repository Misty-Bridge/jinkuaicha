"""Real jkc_archive CLI + PG. Set JKC_TEST_ARCHIVE to the locally built executable."""
from __future__ import annotations

import concurrent.futures
import json
import os
from pathlib import Path
import re
import time
import unittest

from fixtures import MON, TUE, before, configure, seed, sql_json
from isolation import Sandbox


class Archive(unittest.TestCase):
    maxDiff = 300

    @classmethod
    def setUpClass(cls):
        cls.bin = Path(os.environ["JKC_TEST_ARCHIVE"]).resolve(strict=True)
        cls.box = cls.enterClassContext(Sandbox()) if hasattr(cls, "enterClassContext") else cls.open_compat()
        configure(cls.box)

    @classmethod
    def open_compat(cls):
        box = Sandbox().__enter__()
        cls.addClassCleanup(box.__exit__, None, None, None)
        return box

    def invoke(self, day=MON, batch="aa", expect=None, **declared):
        args = [self.bin, "--day", day]
        if batch or declared:
            packet = {"trade_date": day, "batch_id": batch, **declared}
            path = self.box.home / (batch+".json")
            path.write_text(json.dumps(packet), encoding="utf8")
            path.chmod(0o644)
            args.extend(["--batch-file", path])
        if expect is not None:
            args += ["--apply", "--expect", expect]
        return self.box.run(args, env=self.box.runtime(), check=False)

    def result(self, *args, **kwargs):
        out = self.invoke(*args, **kwargs)
        self.assertIn(out.returncode, [0, 3], out.stderr[:250])
        receipt = json.loads(out.stdout)
        self.assertEqual(out.returncode, 3 if kwargs.get("expect") and receipt["state"] != "complete" else 0)
        self.assertRegex(receipt["fingerprint"], r"^[0-9a-f]{64}$")
        saved, missing = receipt["codes"], receipt["missing_codes"]
        self.assertEqual(len(set(saved + missing)), len(saved) + len(missing))
        self.assertEqual(set(saved + missing), set(receipt["expected_codes"]))
        self.assertEqual(len(saved), receipt["saved"])
        self.assertEqual(len(saved + missing), receipt["expected"])
        self.assertEqual(receipt["price_saved"] + len(receipt["zero_codes"]), len(saved))
        if receipt["state"] == "complete":
            self.assertFalse(missing)
            self.assertGreaterEqual(100*receipt["price_saved"], 95*receipt["expected"])
        return receipt

    def publish(self, day=MON, batch="aa"):
        preview = self.result(day, batch)
        self.assertEqual(preview["written"], 0)
        receipt = self.result(day, batch, expect=preview["fingerprint"])
        self.assertEqual(receipt["state"], preview["state"])
        return receipt

    def denied(self, *args, **kwargs):
        result = self.invoke(*args, **kwargs)
        self.assertEqual(result.returncode, 2)
        self.assertEqual(result.stdout, "")
        self.assertNotRegex(result.stderr, r"(?i)host=|dbname=|/tmp/|synthetic-|SELECT |INSERT ")

    def snapshot(self):
        return self.box.sql("""
          SELECT md5(string_agg(to_jsonb(x)::text,',' ORDER BY code,trade_date)) FROM fund_daily x;
          SELECT md5(string_agg(to_jsonb(x)::text,',' ORDER BY code)) FROM fund_info x;
          SELECT count(*) FROM jkc_archive_revision;
        """)

    def test_reconstruct_monday_partial_reclaim(self):
        # Synthetic partition only. No production data or claim about the 46 unsupported gaps.
        s = seed(self.box, n=2126, zero_count=48, witnessed=2, late=3, legacy=True)
        previous = self.box.sql("SELECT to_jsonb(a) FROM archive_daily a")
        baseline = self.snapshot()
        first = self.result()
        self.assertEqual(first["legacy"]["saved"], 2075)
        self.assertEqual(len(first["legacy"]["missing_codes"]), 51)
        self.assertEqual(len(first["pure_nav_trading"]), 48)
        self.assertEqual(set(first["pending_info"]), set(s["pending"]))
        self.assertEqual(first["state"], "partial")
        self.assertEqual(self.snapshot(), baseline)
        a = self.publish()
        self.assertEqual((a["price_saved"], a["saved"], len(a["missing_codes"])), (2075, 2077, 49))
        self.box.sql(f"""INSERT INTO fund_info(code,name,market,listing_date,fund_type,redeem_days)
             SELECT c,'already supplied '||c,'SH',date '{MON}'-11,'index',NULL
             FROM jsonb_array_elements_text({sql_json(s["pending"])}) c;""")
        prior_name = self.box.sql("SELECT md5(string_agg(to_jsonb(i)::text,',' ORDER BY code)) FROM fund_info i")
        b = self.publish(batch="late")
        self.assertEqual((b["state"], b["expected"], b["price_saved"], b["saved"]),
                         ("partial", 2126, 2078, 2080))
        self.assertEqual(set(b["missing_codes"]), set(s["zeros"][2:]))
        self.assertEqual(b["pending_info"], [])
        self.assertEqual(prior_name, self.box.sql("SELECT md5(string_agg(to_jsonb(i)::text,',' ORDER BY code)) FROM fund_info i"))
        self.assertEqual(previous, self.box.sql("SELECT to_jsonb(a) FROM archive_daily a"))
        self.assertEqual(self.box.sql(f"""SELECT count(*) FROM fund_daily
            WHERE trade_date='{MON}' AND data_source IS NULL AND suspension_status='trading'
              AND volume IS NULL AND amount IS NULL AND nav=1 AND fetch_batch_id IS NULL"""), "46")
        self.assertEqual(self.box.sql(f"""SELECT count(*) FROM fund_daily
            WHERE trade_date='{MON}' AND premium_rate=2 AND close=1.02 AND volume=100"""), "2078")

    def test_reconstruct_tuesday_separate_denominator(self):
        # 2125 recently active is a sample size here, not a known archive denominator.
        s = seed(self.box, day=TUE, n=2125, zero_count=43, witnessed=4, unknown_count=2)
        r = self.publish(TUE)
        self.assertEqual(r["state"], "partial")
        self.assertEqual(len(r["pure_nav_trading"]), 41)
        self.assertEqual(len(r["zero_codes"]), 4)
        self.assertEqual(set(r["missing_codes"]), set(s["zeros"][4:]))

    def test_default_trading_zero_proof_and_legacy_columns(self):
        s = seed(self.box)
        z = s["zeros"][0]
        raw = self.box.sql(f"SELECT suspension_status FROM fund_daily WHERE trade_date='{MON}' AND code='{z}'")
        self.assertEqual(raw, "trading")
        out = self.publish()
        self.assertEqual(out["state"], "complete")
        self.assertEqual(out["zero_codes"], [z])
        row = self.box.scalar(f"SELECT to_jsonb(d) FROM fund_daily d WHERE trade_date='{MON}' AND code='{z}'")
        self.assertEqual([row[k] for k in ("data_source","suspension_status","close","volume","amount",
                                          "premium_rate","nav","nav_date","nav_source","fetch_batch_id")],
                         ["verified_zero","unknown",None,0,0,None,1,MON,"lsjz","aa"])

    def test_default_trading_is_never_a_zero_without_evidence(self):
        s = seed(self.box, witnessed=0)
        a = self.publish()
        self.assertEqual(a["missing_codes"], s["zeros"])
        self.assertEqual(a["state"], "partial")
        self.assertEqual(a["zero_codes"], [])

    def test_single_field_conflicts(self):
        # Change one field at a time while leaving a complete independent proof.
        seed_data = seed(self.box)
        z = seed_data["zeros"][0]
        where = f"WHERE code='{z}' AND trade_date='{MON}'"
        original = self.box.sql(f"SELECT to_jsonb(d) FROM fund_daily d {where}")
        for change in ("open=1","high=1","low=1","close=1","volume=1","volume=0","amount=0",
                       "amount=1","turnover_rate=0","change_pct=0","premium_rate=0","float_share=1",
                       "total_share=1","nav_source='other'","nav_type='estimated'","nav_date=trade_date-1",
                       "nav_date=trade_date+1","nav=0","data_source='other'","fetch_batch_id='earlier'",
                       "suspension_status='suspended'"):
            with self.subTest(change=change):
                self.box.sql(f"""DELETE FROM fund_daily {where};
                    INSERT INTO fund_daily SELECT * FROM jsonb_populate_record(NULL::fund_daily,'{original}');
                    UPDATE fund_daily SET {change} {where};""")
                pre = self.snapshot()
                out = self.result()
                self.assertNotIn(z, out["zero_codes"])
                self.assertIn(z, out["missing_codes"])
                self.assertEqual(pre, self.snapshot())

    def test_fingerprint_and_duplicate(self):
        s = seed(self.box)
        first = self.result()
        self.box.sql(f"UPDATE fund_daily SET amount=5 WHERE code='{s['zeros'][0]}' AND trade_date='{MON}'")
        before_state = self.snapshot()
        self.denied(expect=first["fingerprint"])
        self.assertEqual(before_state, self.snapshot())
        self.box.sql(f"UPDATE fund_daily SET amount=NULL WHERE code='{s['zeros'][0]}' AND trade_date='{MON}'")
        success = self.publish()
        after = self.snapshot()
        replay = self.result(expect=success["fingerprint"])
        self.assertTrue(replay["replayed"])
        self.denied(expect=success["fingerprint"], expected=s["codes"][:-1])
        self.assertEqual(after, self.snapshot())

    def test_never_shrink_or_replace_members(self):
        s = seed(self.box, legacy=True, witnessed=0)
        old = s["zeros"][0]
        self.box.sql(f"DELETE FROM fund_category WHERE code='{old}'; INSERT INTO fund_category VALUES ('599998','ETF');")
        out = self.result()
        self.assertIn(old, out["missing_codes"])
        self.assertEqual(out["universe"], 21)
        self.denied(expected=s["saved"])
        self.denied(expected=s["codes"]+[old])

    def test_bad_proof_and_wrong_day(self):
        seed(self.box, n=40, zero_count=2, witnessed=2)
        for path, value in [("history,rows", []), ("history,sha256", "bad"), ("quote,batch_id", "old"),
                            ("quote,timestamp", MON+"T15:10:01+08:00"), ("control,code","599999"),
                            ("control,quote,volume", 0), ("official,at", before(MON)+"T20:30:00+08:00"),
                            ("control,official,source","other")]:
            with self.subTest(path=path):
                saved = self.box.sql("SELECT jsonb_object_agg(code,evidence) FROM jkc_ingest_zero")
                self.box.sql("UPDATE jkc_ingest_zero SET evidence=jsonb_set(evidence,'{"+path+"}',"+sql_json(value)+")")
                self.assertEqual(self.result()["zero_codes"], [])
                self.box.sql(f"UPDATE jkc_ingest_zero SET evidence='{saved}'::jsonb->code")

    def test_date_and_authority(self):
        seed(self.box, authorize=False)
        before_state = self.snapshot()
        preview = self.result()
        self.denied(expect=preview["fingerprint"])
        for invalid in ("2024-12-22","2025-02-29","2100-01-01","2024-12-2","2024-12-24"):
            with self.subTest(day=invalid):
                if invalid == TUE:
                    self.box.sql(f"UPDATE trade_calendar SET is_trading=false WHERE trade_date='{TUE}'")
                self.denied(day=invalid)
        self.box.sql("DELETE FROM trade_calendar WHERE trade_date < '2024-12-20'")
        self.denied()
        self.assertEqual(self.snapshot(), before_state)

    def test_missing_active_cannot_meet_threshold(self):
        seed(self.box,n=21,zero_count=2,witnessed=0)
        self.box.sql("DELETE FROM jkc_ingest_quote")
        pre = self.snapshot()
        x = self.publish()
        self.assertEqual(x["state"], "failed")
        self.assertEqual(x["saved"], 0)
        self.assertEqual(pre.splitlines()[:2], self.snapshot().splitlines()[:2])

    def test_verify_write_guard_rolls_back_entire_batch(self):
        s = seed(self.box)
        z = s["zeros"][0]
        self.box.sql(f"""CREATE FUNCTION qa_corrupt() RETURNS trigger LANGUAGE plpgsql AS $$
          BEGIN IF NEW.code='{z}' AND NEW.data_source='verified_zero' THEN NEW.volume:=101; END IF;
            RETURN NEW;
          END $$;
          CREATE TRIGGER qa_corrupt BEFORE UPDATE ON fund_daily FOR EACH ROW EXECUTE FUNCTION qa_corrupt();""")
        try:
            preview = self.result()
            before_state = self.snapshot()
            self.denied(expect=preview["fingerprint"])
            self.assertEqual(self.snapshot(), before_state)
        finally:
            self.box.sql("DROP TRIGGER qa_corrupt ON fund_daily; DROP FUNCTION qa_corrupt()")

    def test_wrong_nonempty_batch_never_passes_readback(self):
        s = seed(self.box)
        z = s["zeros"][0]
        self.box.sql(f"""CREATE FUNCTION qa_stamp() RETURNS trigger LANGUAGE plpgsql AS $$
          BEGIN IF NEW.code='{z}' THEN NEW.fetch_batch_id:='unrelated'; END IF;
            RETURN NEW;
          END $$;
          CREATE TRIGGER qa_stamp BEFORE UPDATE ON fund_daily FOR EACH ROW EXECUTE FUNCTION qa_stamp();""")
        try:
            p = self.result()
            before_state = self.snapshot()
            self.denied(expect=p["fingerprint"])
            self.assertEqual(self.snapshot(), before_state)
        finally:
            self.box.sql("DROP TRIGGER qa_stamp ON fund_daily; DROP FUNCTION qa_stamp()")

    def test_success_protected_across_multiple_failures(self):
        s = seed(self.box)
        z = s["zeros"][0]
        self.assertEqual(self.publish()["state"], "complete")
        self.box.sql("DELETE FROM jkc_ingest_zero")
        lost = self.publish(batch="gap1")
        self.assertEqual(lost["state"], "failed")
        self.assertIn(z, lost["protected_codes"])
        retry = self.result(batch="gap2")
        self.assertEqual(retry["state"], "failed")
        self.assertIn(z, retry["missing_codes"])

    def test_late_nav_between_review_and_write(self):
        s = seed(self.box)
        p = self.result()
        self.box.sql(f"UPDATE fund_daily SET nav=1.04 WHERE trade_date='{MON}' AND code='{s['saved'][0]}'")
        before_state = self.snapshot()
        self.denied(expect=p["fingerprint"])
        self.assertEqual(before_state, self.snapshot())

    def test_existing_real_price_beats_zero(self):
        s = seed(self.box)
        z = s["zeros"][0]
        self.box.sql(f"""UPDATE fund_daily SET close=1.03,volume=3,amount=309,data_source='tencent_kline'
              WHERE trade_date='{MON}' AND code='{z}'""")
        success = self.publish()
        self.assertIn(z, success["codes"])
        self.assertNotIn(z, success["zero_codes"])
        self.assertEqual(self.box.sql(f"""SELECT count(*) FROM fund_daily WHERE code='{z}'
          AND trade_date='{MON}' AND close=1.03 AND volume=3 AND premium_rate=3"""), "1")

    def test_only_verified_listing_controls_eligibility(self):
        s = seed(self.box, witnessed=0)
        z = s["zeros"][0]
        self.box.sql(f"UPDATE fund_info SET listing_date=date '{MON}'+1 WHERE code='{z}'")
        self.assertIn(z, self.result()["missing_codes"])
        self.box.sql(f"""UPDATE fund_info SET listing_date=date '{MON}'-11 WHERE code='{z}';
          INSERT INTO jkc_ingest_listing(code,inception_date,listed_on,listing_source)
          VALUES ('{z}',date '{MON}'-11,date '{MON}'+1,'listing_notice')""")
        output = self.result()
        self.assertNotIn(z, output["expected_codes"])
        self.assertEqual(output["excluded"][z], "unlisted")

    def test_two_writers_one_revision(self):
        seed(self.box)
        f = self.result(batch=None)["fingerprint"]
        def write():
            return self.invoke(batch=None, expect=f).returncode
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as group:
            results = [f.result() for f in [group.submit(write),group.submit(write)]]
        self.assertIn(0,results)
        self.assertTrue(all(s in (0,2) for s in results))
        self.assertEqual(self.box.sql("SELECT count(*) FROM jkc_archive_revision"),"1")
        self.assertTrue(self.result(batch=None,expect=f)["replayed"])

    def test_late_legacy_and_new_revisions_must_not_erase_prior_success(self):
        initial = seed(self.box, n=40, zero_count=2, witnessed=1)
        first = self.publish(batch="original")
        self.assertEqual(first["state"], "partial")
        prior = self.box.sql("SELECT md5(receipt::text) FROM jkc_archive_revision WHERE revision=1")
        before_legacy = self.result(batch="second")
        old = dict(expected=40, saved=38, codes=initial["saved"],
                   missing_codes=initial["zeros"], excluded={}, universe=40,
                   pending_info_codes=[], price_saved=38)
        self.box.sql(f"""INSERT INTO archive_daily(trade_date,due_at,state,run_id,attempts,
            expected,saved,receipt) VALUES('{MON}','{TUE}T08:30:00+08:00','manual','late',3,40,38,{sql_json(old)})""")
        self.denied(batch="second", expect=before_legacy["fingerprint"])
        self.assertEqual(self.box.sql("SELECT count(*) FROM jkc_archive_revision"), "1")
        recheck = self.publish(batch="reviewed")
        self.assertEqual(set(recheck["codes"]), set(first["codes"]))
        self.assertEqual(recheck["legacy"]["saved"], 38)
        self.box.sql("DELETE FROM jkc_ingest_zero")
        for i in range(3):
            fail = self.publish(batch="unverified"+str(i))
            self.assertEqual(fail["state"], "failed")
            self.assertTrue(set(first["codes"]).issubset(fail["protected_codes"]))
        self.assertEqual(prior, self.box.sql("SELECT md5(receipt::text) FROM jkc_archive_revision WHERE revision=1"))

    def test_shared_old_batch_per_code_readback(self):
        s = seed(self.box)
        live, legacy = s["saved"][:2]
        self.box.sql(f"""UPDATE fund_daily SET fetch_batch_id='common',premium_rate=2
          WHERE code IN ('{live}','{legacy}') AND trade_date='{MON}';
          UPDATE fund_daily SET premium_rate=1.75 WHERE code='{live}' AND trade_date='{MON}';""")
        receipt = self.publish(batch="changed")
        self.assertEqual(receipt["state"], "complete")
        self.assertEqual(self.box.scalar(f"""SELECT jsonb_object_agg(code,fetch_batch_id)
           FROM fund_daily WHERE trade_date='{MON}' AND code IN ('{live}','{legacy}')"""),
                         {live: "changed", legacy: "common"})
        before_state = self.snapshot()
        self.publish(batch="another")
        self.assertEqual(before_state.splitlines()[0], self.snapshot().splitlines()[0])

    def test_cross_code_proof_under_valid_batch_is_rejected(self):
        s = seed(self.box, n=80, zero_count=4, witnessed=4)
        a, b = s["zeros"][::2]
        self.box.sql(f"""UPDATE jkc_ingest_zero z SET evidence=jsonb_set(z.evidence,'{{history}}',
          (SELECT evidence->'history' FROM jkc_ingest_zero WHERE code='{b}')) WHERE z.code='{a}'""")
        receipt = self.publish()
        self.assertEqual(receipt["missing_codes"], [a])
        self.assertIn(b, receipt["zero_codes"])
        self.assertNotIn(a, receipt["zero_codes"])

    def test_legacy_table_readonly_without_new_objects(self):
        seed(self.box, legacy=True)
        self.box.sql("BEGIN; ALTER TABLE jkc_archive_revision RENAME TO qa_hidden_rev;"
                     "ALTER TABLE jkc_archive_authority RENAME TO qa_hidden_allow;"
                     "ALTER TABLE jkc_ingest_quote RENAME TO qa_hidden_quote; COMMIT;")
        try:
            preview = self.result()
            self.assertEqual(preview["legacy"]["saved"], 19)
            self.assertEqual(preview["state"], "partial")
            self.denied(expect=preview["fingerprint"])
            self.assertEqual(self.box.sql("SELECT count(*) FROM qa_hidden_rev"), "0")
        finally:
            self.box.sql("ALTER TABLE qa_hidden_rev RENAME TO jkc_archive_revision;"
                         "ALTER TABLE qa_hidden_allow RENAME TO jkc_archive_authority;"
                         "ALTER TABLE qa_hidden_quote RENAME TO jkc_ingest_quote;")

    def test_legacy_writer_and_authority_conflict(self):
        seed(self.box, legacy=True)
        self.box.sql("UPDATE archive_daily SET state='queued'")
        before_state = self.snapshot().splitlines()[:2]
        for name in ("queued", "running"):
            self.box.sql(f"UPDATE archive_daily SET state='{name}'")
            receipt = self.result(batch="legacy-"+name)
            self.assertEqual(receipt["state"], "failed")
            self.assertEqual(receipt["reason"], "legacy_writer_active")
            self.assertEqual(before_state, self.snapshot().splitlines()[:2])
        self.box.sql("UPDATE archive_daily SET state='manual'")
        f = self.result()["fingerprint"]
        self.box.sql("DELETE FROM jkc_archive_authority")
        self.denied(expect=f)
        self.assertEqual(before_state, self.snapshot().splitlines()[:2])

    def test_role_cannot_ddl_or_mutate_ledgers(self):
        seed(self.box)
        for statement in ("CREATE TABLE unexpected(id int)", "UPDATE fund_info SET name='x'",
                          "DELETE FROM archive_daily", "DELETE FROM jkc_archive_revision",
                          "DELETE FROM jkc_archive_authority", "UPDATE jkc_ingest_zero SET evidence='{}'"):
            with self.subTest(task=statement.split()[0]):
                with self.assertRaisesRegex(RuntimeError, "permission denied"):
                    self.box.sql(statement, user="qa_worker")
        self.assertEqual(self.publish()["state"], "complete")

    def test_restart_and_redelivery(self):
        seed(self.box)
        f = self.publish()["fingerprint"]
        self.box.redis_line("SET qa:ephemeral 1")
        self.box.stop_redis()
        self.box.stop_pg()
        self.box.start_pg()
        replay = self.result(expect=f)
        self.assertTrue(replay["replayed"])
        self.assertEqual(self.box.sql("SELECT count(*) FROM jkc_archive_revision"), "1")
        self.box.start_redis()
        self.assertEqual(self.box.redis_line("EXISTS qa:ephemeral"), ":0")


if __name__ == "__main__":
    unittest.main(verbosity=2)

