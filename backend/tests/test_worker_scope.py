"""The market-only writer must never be able to append an archive revision."""
from __future__ import annotations

from contextlib import contextmanager
import json
import os
from pathlib import Path
import select
import subprocess
import unittest

from fixtures import MON, seed
from isolation import ROOT, Sandbox

ROLES = {"market": "qa_market", "archive": "qa_archive"}
REVISION = "jkc_archive_revision"
CHECKS = {f"{pool}_{op}" for pool in ("live", "fresh") for op in ("validate", "probe", "fence")}
# All of these are forbidden even for a worker allowed to append revisions.
PROTECTED = (
    ("UPDATE(receipt)", REVISION),
    ("DELETE", REVISION),
    ("TRUNCATE", REVISION),
    ("TRIGGER", REVISION),
    ("UPDATE(first_day)", "jkc_archive_authority"),
    ("INSERT", "jkc_archive_authority"),
    ("INSERT(manifest)", "jkc_archive_excerpt_release"),
    ("DELETE", "jkc_archive_excerpt_release"),
    ("UPDATE(state)", "archive_daily"),
    ("INSERT", "archive_daily"),
    ("UPDATE(activated_at)", "archive_activation"),
    ("TRUNCATE", "archive_activation"),
)


def install(db, profile, *, check=True):
    params = "\\set worker " + ROLES[profile] + "\n"
    if profile == "market":
        params += "\\set market_only 1\n"
    return db.run(
        [db.cli, "-X", "-qAt", "-v", "ON_ERROR_STOP=1", "-d", "postgres"],
        text=params + (ROOT / "ingest/worker-grants.sql").read_text(encoding="utf8"),
        check=check,
    )


def preflight(db, profile, archive=None):
    env = db.runtime(ROLES[profile])
    if archive is True or (archive is None and profile == "archive"):
        env["JKC_INGEST_ARCHIVE_ENABLED"] = "1"
    assert "JKC_INGEST_ENABLED" not in env
    binary = Path(os.environ["JKC_TEST_WORKER"]).resolve(strict=True)
    return json.loads(db.run([binary, "--preflight", MON], env=env).stdout)


def read_line(proc):
    if not select.select([proc.stdout], [], [], 10)[0]:
        raise RuntimeError("scope driver timed out")
    line = proc.stdout.readline()
    if not line:
        raise RuntimeError("scope driver exited unexpectedly")
    return line.strip()


@contextmanager
def live_driver(db, profile):
    binary = Path(os.environ["JKC_TEST_SCOPE"]).resolve(strict=True)
    with subprocess.Popen(
        [binary, profile], cwd=db.home,
        env={**db.runtime(ROLES[profile]), "PGPASSFILE": str(db.home / "unused")},
        text=True, stdin=subprocess.PIPE, stdout=subprocess.PIPE, **db.run_as,
    ) as proc:
        try:
            if read_line(proc) != "ready":
                raise RuntimeError("worker claim failed")

            def check():
                proc.stdin.write("check\n")
                proc.stdin.flush()
                return json.loads(read_line(proc))

            yield check
            proc.stdin.write("stop\n")
            proc.stdin.flush()
            if proc.wait(timeout=8):
                raise RuntimeError("scope driver did not exit cleanly")
        finally:
            db.stop(proc)


@contextmanager
def extra_grant(db, right, table, grantee):
    db.sql(f"GRANT {right} ON {table} TO {grantee}")
    try:
        yield
    finally:
        db.sql(f"REVOKE {right} ON {table} FROM {grantee}")


class WorkerScope(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        local = Sandbox()
        cls.db = local.__enter__()
        cls.addClassCleanup(local.__exit__, None, None, None)
        cls.db.schema("storage/schema.sql", "ingest/schema.sql", "ingest/worker.sql",
                      "storage/archive.sql")
        cls.db.sql("""
            REVOKE CREATE ON SCHEMA public FROM PUBLIC;
            ALTER TABLE fund_daily ALTER COLUMN suspension_status SET DEFAULT 'trading';
            CREATE ROLE qa_market LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOBYPASSRLS;
            CREATE ROLE qa_archive LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOBYPASSRLS;
            CREATE ROLE qa_group NOLOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE NOBYPASSRLS;
            GRANT qa_group TO qa_market;
        """)
        for profile in ROLES:
            install(cls.db, profile)
        seed(cls.db)

    def tearDown(self):
        # No test is allowed to launch the scheduler or submit a real archive.
        for table in ("jkc_ingest_job", "jkc_ingest_attempt", REVISION, "archive_daily"):
            self.assertEqual(self.db.sql(f"SELECT count(*) FROM {table}"), "0")
        for profile in ROLES:
            self.assertTrue(preflight(self.db, profile)["can_start"])

    def test_correct_roles_and_profile_mismatch(self):
        for profile in ROLES:
            with self.subTest(profile=profile):
                enabled = profile == "archive"
                status = preflight(self.db, profile)
                self.assertTrue(status["can_start"] and status["market_ready"])
                self.assertEqual(status["mode"], "ready")
                self.assertEqual(status["archive_enabled"], enabled)
                self.assertEqual(status["archive_acl"], enabled)
                self.assertTrue(status["archive_authorized"])
                self.assertFalse(preflight(self.db, profile, not enabled)["can_start"])

    def test_temp_independent_and_legacy_without_optional_table(self):
        self.db.sql("""REVOKE TEMP ON DATABASE postgres FROM PUBLIC;
                       ALTER TABLE archive_activation RENAME TO qa_unused_activation;""")
        try:
            for profile in ROLES:
                result = preflight(self.db, profile)
                self.assertTrue(result["can_start"])
                self.assertFalse(result["temp"])
        finally:
            self.db.sql("""ALTER TABLE qa_unused_activation RENAME TO archive_activation;
                           GRANT TEMP ON DATABASE postgres TO PUBLIC;""")

    def test_install_and_preflight_reject_drift(self):
        for right in ("INSERT", "INSERT(batch_id)"):
            for target in ("qa_market", "qa_group", "PUBLIC"):
                with self.subTest(right=right, target=target):
                    with extra_grant(self.db, right, REVISION, target):
                        status = preflight(self.db, "market")
                        self.assertTrue(status["archive_acl"])
                        self.assertFalse(status["can_start"])
                        self.assertEqual(status["mode"], "writer_scope")
                        self.assertNotEqual(install(self.db, "market", check=False).returncode, 0)
        for profile, role in ROLES.items():
            for right, table in PROTECTED:
                with self.subTest(profile=profile, right=right, table=table):
                    with extra_grant(self.db, right, table, role):
                        status = preflight(self.db, profile)
                        self.assertFalse(status["can_start"])
                        self.assertEqual(status["mode"], "writer_scope")
                        self.assertNotEqual(install(self.db, profile, check=False).returncode, 0)

    def test_reconnect_and_in_transaction_guards(self):
        for profile, role in ROLES.items():
            with live_driver(self.db, profile) as check:
                self.assertEqual(check(), dict.fromkeys(CHECKS, True))
                cases = [(right, table, role) for right, table in PROTECTED]
                if profile == "market":
                    cases.extend((right, REVISION, target)
                                 for right in ("INSERT", "INSERT(batch_id)")
                                 for target in (role, "qa_group", "PUBLIC"))
                for right, table, target in cases:
                    with self.subTest(role=role, target=target, right=right, table=table):
                        with extra_grant(self.db, right, table, target):
                            self.assertEqual(check(), dict.fromkeys(CHECKS, False))
                        self.assertEqual(check(), dict.fromkeys(CHECKS, True))

    def test_archive_requires_whole_insert(self):
        with live_driver(self.db, "archive") as check:
            self.db.sql(f"REVOKE INSERT ON {REVISION} FROM qa_archive")
            try:
                self.assertEqual(check(), dict.fromkeys(CHECKS, False))
                with extra_grant(self.db, "INSERT(batch_id)", REVISION, "qa_archive"):
                    self.assertEqual(check(), dict.fromkeys(CHECKS, False))
            finally:
                self.db.sql(f"GRANT INSERT ON {REVISION} TO qa_archive")
            self.assertEqual(check(), dict.fromkeys(CHECKS, True))


if __name__ == "__main__":
    unittest.main(verbosity=2)
