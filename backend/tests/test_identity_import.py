"""Cold, disposable import of a synthetic 29-account projection through the real CLI.

Only the in-memory pipe carries the generated projection. Neither requests, account
details nor credentials appear in test output. All clusters are private to the test.
"""
from __future__ import annotations

import copy
import ctypes
import json
import os
from pathlib import Path
import secrets
import unittest

from identity_http import ID_DB, identity_env, install_identity
from isolation import ROOT, Sandbox
from market_http import LocalMarket
from test_identity_http import Client, png

TOTALS = "29,23,97,8,0,1,1,0"
SUMMARY = {"users","verified","pending","favorites","owners","settings","avatars",
           "source_admins","banned","added","changed","generation","sealed"}


def synthetic_proof(secret):
    """Generate a disposable legacy login fixture with the platform's libxcrypt."""
    lib = ctypes.CDLL("libcrypt.so.1")
    lib.crypt_gensalt.argtypes = [ctypes.c_char_p, ctypes.c_ulong, ctypes.c_char_p, ctypes.c_int]
    lib.crypt_gensalt.restype = ctypes.c_char_p
    lib.crypt.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    lib.crypt.restype = ctypes.c_char_p
    salt = lib.crypt_gensalt(b"$2b$", 5, secrets.token_bytes(16), 16)
    if not salt:
        raise RuntimeError("platform bcrypt fixture unavailable")
    result = lib.crypt(secret.encode("ascii"), salt)
    if not result or len(result) != 60:
        raise RuntimeError("unsupported libxcrypt fixture")
    return result.decode("ascii")


def source(box):
    """Execute the bundled SQL against a fresh DB with the old relation shapes."""
    password = secrets.token_urlsafe(20)
    proof = synthetic_proof(password)
    box.sql("CREATE DATABASE qa_source")
    box.sql(f"""
        CREATE SCHEMA auth;
        CREATE TABLE auth.users AS
          SELECT gen_random_uuid() AS id, 'case'||i||'@example.invalid' AS email,
                 CASE WHEN i<=23 THEN now() END AS email_confirmed_at,
                 '{proof}'::text AS encrypted_password,
                 CASE WHEN i=23 THEN now()+interval '1 day' END AS banned_until,
                 NULL::timestamptz AS deleted_at, now()-interval '2 years' AS created_at,
                 now()-interval '1 month' AS last_sign_in_at, i AS ordinal
          FROM generate_series(1,29) i;
        CREATE TABLE auth.mfa_factors (id uuid);
        CREATE TABLE profiles AS
          SELECT id,email,'合成'||ordinal AS nickname,
                 CASE WHEN ordinal=1 THEN 'admin' ELSE 'user' END AS role,
                 'active'::text AS status,NULL::text AS avatar_url
          FROM auth.users;
        CREATE TABLE fund_favorites AS
          SELECT id AS user_id, (160000 + (ordinal-1)*13 + n)::text AS fund_code,
                 now()-n*interval '1 day' AS added_at
          FROM auth.users u CROSS JOIN LATERAL
            generate_series(1, CASE WHEN u.ordinal=1 THEN 13 ELSE 12 END) n
          WHERE ordinal<=8;
        CREATE TABLE user_settings (
          user_id uuid, dark_mode text, default_page text, page_size int,
          show_suspended boolean, columns_config jsonb);
    """, db="qa_source")
    data = json.loads(box.sql((ROOT/"identity/source.sql").read_text(encoding="utf8"), db="qa_source"))
    if len(data["rows"]) != 29 or any(r["credential"] for r in data["rows"] if not r["confirmed"]):
        raise RuntimeError("source projection did not preserve the verification boundary")
    return data, password


class Import(unittest.TestCase):
    def setUp(self):
        fixture = Sandbox()
        self.db = fixture.__enter__()
        self.addCleanup(fixture.__exit__, None, None, None)
        install_identity(self.db, with_market=False)
        self.db.sql("ALTER ROLE qa_import LOGIN; GRANT CONNECT ON DATABASE qa_accounts TO qa_import")
        self.data, self.password = source(self.db)
        self.program = Path(os.environ["JKC_TEST_IMPORT"]).resolve(strict=True)

    def command(self, mode, *, generation=0, projection=None, totals=TOTALS, reject=False):
        env = self.db.runtime("qa_import", ID_DB)
        for key in ("PGOPTIONS", "PGPASSFILE", "JKC_DATABASE_URL"):
            env.pop(key)
        argv = [self.program, "--" + mode]
        if mode != "check":
            argv += ["--expect", totals, "--generation", str(generation)]
        content = json.dumps(self.data if projection is None else projection)
        result = self.db.run(argv, env=env, text=content, check=False)
        if reject:
            self.assertEqual(result.returncode, 2)
            self.assertFalse(result.stdout)
            self.assertTrue(result.stderr.strip().endswith("identity staging refused"))
            return None
        if result.returncode:
            # Do not propagate libpq or input data to test logs.
            detail = "db" if "database refusal" in result.stderr else "input"
            raise AssertionError(f"synthetic {mode} failed ({detail})")
        summary = json.loads(result.stdout)
        self.assertEqual(set(summary), SUMMARY)
        self.assertTrue(all(type(x) in (int,bool) for x in summary.values()))
        return summary

    def web(self):
        server = LocalMarket(self.db, port=28094)
        self.addCleanup(server.stop)
        server.start(env=identity_env(self.db, role="identity", enabled=False))
        return server

    def user(self, api, index):
        client = Client(api)
        client.password = self.password
        client.address = f"case{index}@example.invalid"
        return client

    def test_seal_gate_group_totals_and_first_login(self):
        preview = self.command("check")
        self.assertEqual([preview[k] for k in ("users","verified","pending","favorites","owners",
                                               "settings","source_admins","banned","added")],
                         [29,23,6,97,8,0,1,1,29])
        self.assertEqual(self.db.sql("SELECT count(*) FROM jkc_identity.accounts",ID_DB), "0")
        self.assertEqual(self.command("apply")["generation"], 1)
        repeated = self.command("apply", generation=1)
        self.assertEqual([repeated[k] for k in ("added","changed","generation")], [0,0,1])
        self.command("apply", generation=0, reject=True)
        self.command("seal", totals="29,23,96,8,0,1,1,0", generation=1, reject=True)
        api = self.web()
        self.user(api,1).call("auth/capabilities", expect=503)
        self.assertTrue(self.command("seal", generation=1)["sealed"])
        # No traffic until the cold snapshot has been explicitly sealed.
        member = self.user(api, 1)
        member.login()
        self.assertEqual(member.call("auth/me")["role"], "user")
        self.assertEqual({r["fund_code"] for r in member.call("watchlist")},
                         {str(160000+i) for i in range(1,14)})
        second = self.user(api, 2)
        second.login()
        self.assertEqual({r["fund_code"] for r in second.call("watchlist")},
                         {str(160000+i) for i in range(14,26)})
        for index in (23,24):
            blocked = self.user(api,index)
            blocked.call("auth/login","POST",dict(email=blocked.address,password=blocked.password),expect=401)
        self.assertEqual(self.db.sql("""
          SELECT count(*) FILTER(WHERE password_hash LIKE '$argon2id$%'),
                 count(*) FILTER(WHERE state='pending' AND password_hash IS NULL),
                 count(*) FILTER(WHERE state='banned'),count(*) FILTER(WHERE role='admin')
          FROM jkc_identity.accounts
        """,ID_DB), "2|6|1|0")
        member.call("watchlist/160001", "DELETE")
        self.command("apply", generation=1, reject=True)
        self.assertEqual(len(member.call("watchlist")), 12)
        self.assertEqual(len(second.call("watchlist")), 12)

    def test_preflight_rejects_inconsistent_projections_without_mutation(self):
        altered = copy.deepcopy(self.data)
        altered["rows"][1]["profile"]["email"] = altered["rows"][0]["profile"]["email"].upper()
        unverified = copy.deepcopy(self.data)
        next(row for row in unverified["rows"] if not row["confirmed"])["credential"] = next(
            row["credential"] for row in unverified["rows"] if row["confirmed"])
        favorites = copy.deepcopy(self.data)
        chosen = next(row["profile"] for row in favorites["rows"] if row["profile"]["fund_favorites"])
        chosen["fund_favorites"].append(chosen["fund_favorites"][0])
        for changes in (dict(self.data, mfa=1), dict(self.data, profiles=28), dict(self.data, favorites=96),
                        dict(self.data, owners=7), altered, unverified, favorites):
            self.command("apply", projection=changes, reject=True)
        self.assertEqual(self.db.sql("""
            SELECT (SELECT count(*) FROM jkc_identity.accounts),
                   (SELECT count(*) FROM jkc_identity.watchlist),
                   (SELECT count(*) FROM jkc_identity.import_state)
        """,ID_DB), "0|0|0")

    def test_changed_projection_requires_new_generation_and_matching_seal(self):
        self.command("apply")
        amended = copy.deepcopy(self.data)
        now = next(x["profile"] for x in amended["rows"] if x["profile"]["email"]=="case2@example.invalid")
        now["nickname"]="合成改名"
        now["fund_favorites"][0]["fund_code"]="511764"
        self.command("seal", projection=amended, generation=1, reject=True)
        self.command("apply", projection=amended, generation=0, reject=True)
        stats = self.command("apply", projection=amended, generation=1)
        self.assertEqual((stats["generation"], stats["changed"], stats["added"]), (2,1,0))
        self.command("seal", generation=2, reject=True)
        self.command("seal", projection=amended, generation=1, reject=True)
        self.assertTrue(self.command("seal", projection=amended, generation=2)["sealed"])
        member = self.user(self.web(),2)
        member.login()
        self.assertEqual(member.call("auth/me")["nickname"], "合成改名")
        self.assertIn({"fund_code":"511764"}, member.call("watchlist"))

    def test_bounded_avatar_and_settings_migrate_without_fetch(self):
        augmented = copy.deepcopy(self.data)
        selected = next(x for x in augmented["rows"] if x["profile"]["email"]=="case3@example.invalid")
        selected["profile"]["avatar_ref"] = "fixture/small.png"
        selected["profile"]["settings"] = dict(
            dark_mode="dark", page_size=50, show_suspended=False,
            default_page="etf", columns_config=["price","premium_rate"])
        augmented["settings"] = 1
        totals = "29,23,97,8,1,1,1,1"
        self.command("apply", projection=augmented, totals=totals, reject=True)
        selected["avatar_png_hex"] = png().hex()
        self.command("apply", projection=augmented, totals=totals)
        self.command("seal", projection=augmented, totals=totals, generation=1)
        member = self.user(self.web(),3)
        member.login()
        self.assertEqual(member.call("settings"), selected["profile"]["settings"])
        self.assertTrue(member.call("auth/me")["has_avatar"])
        self.assertTrue(member.call("auth/avatar").startswith(b"\x89PNG\r\n\x1a\n"))


if __name__ == "__main__":
    unittest.main()
