"""Exception path for the historical roll-over. Only independently generated local fixtures."""
import datetime as dt
from email.utils import format_datetime
import hashlib
import json
import os
from pathlib import Path
import unittest

from fixtures import BEIJING, before, configure, proof, seed, sql_json
from isolation import Sandbox

DAY = "2026-12-29"
RELEASE = "reviewed-local-v1"
CAPTURE = DAY+"T20:30:00+08:00"


def encode(obj):
    return json.dumps(obj, ensure_ascii=False, separators=(",",":"))


def digest(value):
    return hashlib.sha256(value.encode()).hexdigest()


def samples(zero_codes, ref_codes):
    official, history, extra = [], [], []
    for target, ref in zip(zero_codes, ref_codes):
        entry = proof(DAY,target,ref)
        for rec in (entry,entry["control"]):
            source = rec["official"]
            official.append(dict(**source, code=rec["code"], requested=CAPTURE, status=200,
                                 control=rec["code"]==ref, accepted=True,
                                 source_time=DAY+("T15:05:00+08:00" if source["source"]=="sse"
                                                   else "T15:00:00+08:00")))
            if rec["extra"]:
                extra.append(rec["extra"]["sample"])
        history.append(dict(**entry["history"],requested=CAPTURE,status=200,
                            unit="lots/price_CNY",symbol=("sh" if target[0]=="5" else "sz")+target,
                            has_target=False,prev_matches=True,last=before(DAY),count=1))
    pair = dict(requestedAt=DAY+"T12:29:59.123Z",at=DAY+"T12:30:00.000Z",status=200,
                httpDate=format_datetime(dt.datetime.fromisoformat(CAPTURE).astimezone(dt.timezone.utc),
                                         usegmt=True),sample=extra,sha256=digest(encode(extra)))
    return dict(official=official,history1=history[:1],history2=history[1:],extra=pair)


def register(files, codes):
    manifest = dict(codes=codes,files={})
    for name, body in files.items():
        doc=json.loads(body)
        raw=({entry["code"]:entry["sha256"] for entry in doc}
             if isinstance(doc,list) else {"all": doc["sha256"]})
        manifest["files"][name]=dict(collector=digest("collector-"+name),raw=raw,sha256=digest(body))
    return manifest


class Excerpt(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.bin=Path(os.environ["JKC_TEST_ARCHIVE"]).resolve(strict=True)
        cls.db=Sandbox().__enter__()
        cls.addClassCleanup(cls.db.__exit__,None,None,None)
        configure(cls.db)

    def setUp(self):
        s=seed(self.db, DAY,n=40,zero_count=2,witnessed=0)
        self.db.sql("TRUNCATE jkc_archive_excerpt_release")
        self.targets=s["zeros"]
        self.src=samples(self.targets,s["codes"][:2])
        self.register()

    def register(self):
        self.files={k:encode(v) for k,v in self.src.items()}
        self.manifest=register(self.files,self.targets)
        self.install()

    def install(self):
        self.db.sql(f"""INSERT INTO jkc_archive_excerpt_release(release_id,day,batch_id,manifest)
           VALUES ('{RELEASE}','{DAY}','q1',{sql_json(self.manifest)})
           ON CONFLICT(release_id) DO UPDATE SET manifest=excluded.manifest, batch_id=excluded.batch_id;""")

    def run_cli(self,*,enabled=True,apply=None,denied=False,release=RELEASE,batch="r1",files=None,extra=None):
        path=self.db.home/"review.json"
        body=dict(trade_date=DAY,batch_id=batch,
                  reviewed_excerpt=dict(release_id=release, files=self.files if files is None else files))
        if extra:
            body.update(extra)
        path.write_text(encode(body),encoding="utf8")
        path.chmod(0o644)
        env=self.db.runtime()
        if enabled:
            env["JKC_REVIEWED_EXCERPT"]="1"
        cmd=[self.bin,"--day",DAY,"--batch-file",path]
        if apply:
            cmd+=["--apply","--expect",apply]
        result=self.db.run(cmd,env=env,check=False)
        if denied:
            self.assertEqual(result.returncode,2)
            self.assertFalse(result.stdout)
            self.assertNotIn(RELEASE,result.stderr)
            return None
        self.assertIn(result.returncode,(0,3),result.stderr[:160])
        return json.loads(result.stdout)

    def test_positive_and_provenance(self):
        preview=self.run_cli()
        self.assertEqual(set(preview["zero_codes"]),set(self.targets))
        self.assertEqual(preview["reviewed_excerpt"]["evidence_grade"],"reviewed_excerpt")
        receipt=self.run_cli(apply=preview["fingerprint"])
        self.assertEqual(receipt["state"],"complete")
        for name,proof_item in receipt["zero_evidence"].items():
            self.assertEqual(proof_item["code"],name)
            self.assertEqual(proof_item["evidence_grade"],"reviewed_excerpt")
            self.assertEqual(proof_item["release_id"],RELEASE)
        replay=self.run_cli(apply=preview["fingerprint"])
        self.assertTrue(replay["replayed"])
        self.assertEqual(self.db.sql("SELECT count(*) FROM jkc_archive_revision"),"1")
        self.assertEqual(self.db.sql("SELECT count(*) FROM jkc_ingest_zero"),"0")

    def test_closed_without_matching_readonly_approval(self):
        self.run_cli(enabled=False,denied=True)
        self.run_cli(release="another",denied=True)
        self.db.sql("UPDATE jkc_archive_excerpt_release SET batch_id='another'")
        self.run_cli(denied=True)
        self.install()
        self.db.sql("GRANT INSERT ON jkc_archive_excerpt_release TO qa_worker")
        try:
            self.run_cli(denied=True)
        finally:
            self.db.sql("REVOKE INSERT ON jkc_archive_excerpt_release FROM qa_worker")
        self.db.sql("DELETE FROM jkc_ingest_quote")
        self.run_cli(denied=True)
        self.assertEqual(self.db.sql("SELECT count(*) FROM jkc_archive_revision"),"0")

    def test_digest_rejection(self):
        for name in self.files:
            with self.subTest(file=name):
                self.run_cli(files={**self.files,name:self.files[name]+" "},denied=True)
                key=next(iter(self.manifest["files"][name]["raw"]))
                self.manifest["files"][name]["raw"][key]="1"*64
                self.install()
                self.run_cli(denied=True)
                self.register()
        self.manifest["files"]["extra"]["collector"]=""
        self.install()
        self.run_cli(denied=True)

    def test_rejected_even_if_resealed_by_fixture_owner(self):
        tests=[
            ("official",0,"source_time",DAY+"T14:59:59+08:00"),
            ("official",1,"control",False),
            ("history1",0,"symbol","sz160888"),
            ("history1",0,"has_target",True),
            ("history2",0,"at","2026-12-30T15:00:00+08:00"),
            ("history2",0,"unit","shares/CNY"),
        ]
        for file,index,key,bad in tests:
            with self.subTest(file=file,key=key):
                original=self.src[file][index][key]
                self.src[file][index][key]=bad
                self.register()
                partial=self.run_cli()
                code=self.targets[1 if file=="history2" else 0]
                self.assertIn(code,partial["missing_codes"])
                self.assertNotIn(code,partial["zero_codes"])
                self.src[file][index][key]=original
        self.assertEqual(self.db.sql("SELECT count(*) FROM jkc_archive_revision"),"0")

    def test_sz_requires_matching_control_and_explicit_zero(self):
        for index,field,value in [(0,"f5",None),(0,"f6",1),(0,"f297",20261228),
                                  (0,"f124",0),(0,"f13",1),(0,"f14","other"),
                                  (1,"f5",101),(1,"f6",200),(1,"f2",1022)]:
            with self.subTest(field=field,index=index):
                row=self.src["extra"]["sample"][index]
                saved=row[field]
                row[field]=value
                self.register()
                preview=self.run_cli()
                self.assertEqual(preview["zero_codes"],self.targets[:1])
                row[field]=saved

    def test_prior_and_db_changes_fence_review(self):
        h=self.run_cli()["fingerprint"]
        c=self.targets[0]
        self.db.sql(f"UPDATE fund_daily SET volume=999 WHERE code='{c}' AND trade_date='{before(DAY)}'")
        self.run_cli(apply=h,denied=True)
        self.assertEqual(self.run_cli()["zero_codes"],self.targets[1:])
        self.db.sql(f"UPDATE fund_daily SET data_source='exchange',suspension_status='suspended' "
                    f"WHERE code='{self.targets[1]}' AND trade_date='{DAY}'")
        self.run_cli(apply=h,denied=True)
        self.assertEqual(self.run_cli()["zero_codes"],[])
        self.assertEqual(self.db.sql("SELECT count(*) FROM jkc_archive_revision"),"0")


if __name__=="__main__":
    unittest.main(verbosity=2)
