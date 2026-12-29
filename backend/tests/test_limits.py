"""Two-CPU and private DB limits. Report measured single-process RSS, not a production SLA."""
import json
import os
from pathlib import Path
import sys
import unittest
from fixtures import MON, configure, seed
from isolation import Sandbox

# Limits apply only to the launched test process, never to the user's system.
PROBE = """
import json,os,resource,subprocess,sys,time
resource.setrlimit(resource.RLIMIT_AS,(256*1024*1024,)*2)
resource.setrlimit(resource.RLIMIT_NOFILE,(64,64))
resource.setrlimit(resource.RLIMIT_CPU,(20,20))
available=sorted(os.sched_getaffinity(0))[:2]
os.sched_setaffinity(0,available)
start=time.monotonic()
result=subprocess.run(sys.argv[1:],capture_output=True,timeout=25)
elapsed=time.monotonic()-start
r=resource.getrusage(resource.RUSAGE_CHILDREN)
if result.returncode not in (0,3):
    raise RuntimeError('restricted archive failed '+str(result.returncode))
data=json.loads(result.stdout)
print(json.dumps(dict(cpu_limit=len(available),peak_kib=r.ru_maxrss,wall_ms=round(elapsed*1000,2),
                      cpu_ms=round((r.ru_utime+r.ru_stime)*1000,2),reply_bytes=len(result.stdout),
                      state=data['state'],expected=data['expected'],saved=data['saved'],
                      fingerprint=data['fingerprint'])))
"""


class Limits(unittest.TestCase):
    def test_real_archive_budget(self):
        binary = Path(os.environ["JKC_TEST_ARCHIVE"]).resolve(strict=True)
        with Sandbox() as db:
            configure(db)
            seed(db, n=2126, zero_count=48, witnessed=2, legacy=True)
            db.sql("""
              INSERT INTO fund_category(code,category)
                SELECT (590000+v)::text,'ETF' FROM generate_series(1,515) AS t(v);
              ALTER ROLE qa_worker CONNECTION LIMIT 2;
              ALTER ROLE qa_worker SET work_mem = '4MB';
              ALTER ROLE qa_worker SET statement_timeout='12s';
              ANALYZE fund_daily; ANALYZE fund_info;
            """)
            self.assertEqual(db.sql("SELECT count(*) FROM fund_category"), "2641")
            self.assertEqual(db.sql("SHOW work_mem",user="qa_worker"),"4MB")
            args = [sys.executable, "-I", "-B", "-c", PROBE, binary, "--day", MON]
            for phase in ("preview", "write", "repeat"):
                result = json.loads(db.run(args, env=db.runtime()).stdout)
                self.assertEqual((result['state'],result['expected'],result['saved']), ('partial',2126,2080))
                fingerprint = result.pop("fingerprint")
                if phase == "preview":
                    args += ["--apply","--expect",fingerprint]
                self.assertGreater(result['peak_kib'],0)
                self.assertLess(result['peak_kib'],256*1024)
                print(phase, json.dumps(result,sort_keys=True), flush=True)
            self.assertEqual(db.sql("SELECT count(*) FROM jkc_archive_revision"),"1")


if __name__ == "__main__":
    unittest.main(verbosity=2)
