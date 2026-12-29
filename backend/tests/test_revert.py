"""An archive CLI and the separately deployed restore utilities, on socket-only PG."""
from __future__ import annotations
from hashlib import sha256
import json
import os
from pathlib import Path
import unittest
from fixtures import MON,configure,seed
from isolation import ROOT,Sandbox

UTIL=ROOT/"deploy/archive"


class Restore(unittest.TestCase):
    def setUp(self):
        self.archive=Path(os.environ["JKC_TEST_ARCHIVE"]).resolve(strict=True)
        self.db=Sandbox().__enter__()
        self.addCleanup(self.db.__exit__,None,None,None)
        configure(self.db)
        self.s=seed(self.db,n=40,zero_count=2,witnessed=1,legacy=True)
        self.db.sql("""CREATE ROLE qa_image LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
           CREATE ROLE qa_restore LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
           GRANT USAGE ON SCHEMA public TO qa_image,qa_restore;
           GRANT SELECT ON fund_daily,archive_daily,trade_calendar TO qa_image,qa_restore;
           GRANT SELECT ON jkc_archive_authority,jkc_archive_revision,trade_calendar TO qa_restore;
           GRANT UPDATE,DELETE ON fund_daily TO qa_restore;
           GRANT UPDATE ON jkc_archive_authority TO qa_restore;
           ALTER ROLE qa_image SET default_transaction_read_only=on;""")
        # One row only exists after the batch. Keep a prior price to retain the denominator.
        self.db.sql(f"DELETE FROM fund_daily WHERE trade_date='{MON}' AND code='{self.s['codes'][0]}'")
        self.batch="qa-revert"
        self.before=self.snapshot("before")
        self.before_state=self.market_rows()

    def market_rows(self):
        return self.db.sql("""SELECT md5(jsonb_agg(to_jsonb(k) ORDER BY trade_date,code)::text)
                              FROM fund_daily k;
                              SELECT md5(to_jsonb(a)::text) FROM archive_daily a;""")

    def snapshot(self,label):
        image=self.db.home/(MON+"."+label+".json")
        proc=self.db.run(["bash",UTIL/"day-image.sh",MON,self.db.home,label],
                         env=self.db.runtime("qa_image"),check=False)
        self.assertEqual(proc.returncode,0,proc.stderr[:110])
        self.assertEqual(image.stat().st_mode&0o777,0o400)
        pin=sha256(image.read_bytes()).hexdigest()
        self.assertEqual(proc.stdout.split()[0],pin)
        return pin

    def apply(self):
        payload=json.dumps(dict(batch_id=self.batch))
        cmd=[self.archive,"--day",MON,"--batch-file","-"]
        env=self.db.runtime()
        preview=json.loads(self.db.run(cmd,env=env,text=payload).stdout)
        result=self.db.run(cmd+["--apply","--expect",preview["fingerprint"]],
                           env=env,text=payload,check=False)
        self.assertEqual(result.returncode,3)
        receipt=json.loads(result.stdout)
        self.assertEqual((receipt["price_saved"],receipt["saved"],receipt["state"]),(38,39,"partial"))
        self.assertTrue(receipt["verified"])
        self.after=self.snapshot("after")
        pre,post=[json.loads((self.db.home/(MON+"."+label+".json")).read_bytes())["rows"]
                  for label in ("before","after")]
        by_code={r["code"]:r for r in pre}
        self.delta=sum(by_code.get(r["code"])!=r for r in post)
        self.assertEqual((len(pre),len(post),self.delta),(39,40,39))
        self.assertEqual(self.db.sql("SELECT count(*) FROM jkc_archive_revision"),"1")

    def revert(self,*,batch=None,before=None,count=None,permit=False):
        process=self.db.run(["bash",UTIL/"revert-day.sh",MON,self.db.home,batch or self.batch,
            before or self.before,self.after,str(count or self.delta),"restore"],
            env=self.db.runtime("qa_restore"),check=False)
        self.assertEqual(process.returncode==0,permit)
        self.assertEqual(self.db.sql("SELECT count(*) FROM jkc_archive_revision"),"1")

    def test_restore_only_when_source_ownership_and_delta_match(self):
        self.apply()
        after=self.market_rows()
        self.revert()
        self.db.sql("DELETE FROM jkc_archive_authority")
        self.revert(before="f"*64)
        self.revert(batch="different")
        self.revert(count=1)
        self.assertEqual(self.market_rows(),after)
        self.revert(permit=True)
        self.assertEqual(self.before_state,self.market_rows())
        self.revert()
        self.assertEqual(self.before_state,self.market_rows())

    def test_late_confirmation_survives_attempted_restore(self):
        self.apply()
        self.db.sql(f"""DELETE FROM jkc_archive_authority;
          UPDATE fund_daily SET nav=1.55,nav_date=trade_date,nav_source='lsjz'
          WHERE code='{self.s["codes"][2]}' AND trade_date='{MON}';""")
        changed=self.market_rows()
        self.revert()
        self.assertEqual(self.market_rows(),changed)


if __name__=="__main__":
    unittest.main(verbosity=2)
