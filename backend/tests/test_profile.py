"""Check compiled service boundaries with no external services or user data."""
from __future__ import annotations

import os
from pathlib import Path
import socket
import unittest

from identity_http import ID_DB, identity_env, isolated_accounts
from isolation import Sandbox
from market_http import HOST, ORIGINS, local_market
from test_identity_http import Client


PROFILE = os.environ.get("JKC_TEST_PROFILE", "full")
if PROFILE not in {"full", "identity", "market"}:
    raise RuntimeError("unknown build profile")


class Startup(unittest.TestCase):
    def test_incompatible_role_refuses_before_database_access(self):
        invalid = {"not-a-service"}
        if PROFILE != "full":
            invalid.update({"market", "identity", "modules", "combined"} - {PROFILE})
        program = Path(os.environ["JKC_TEST_SERVER"]).resolve(strict=True)
        with Sandbox() as db:
            app = db.home / "unused"
            for role in sorted(invalid):
                with self.subTest(profile=PROFILE, role=role):
                    # A nonexistent, private Unix socket distinguishes parse-time
                    # rejection from failure trying to connect to a required DB.
                    dsn = f"host={app} dbname=unused user=unused connect_timeout=1"
                    env = {**db.env, "PGHOST":str(app), "PGUSER":"unused",
                           "JKC_DATABASE_URL":dsn, "JKC_IDENTITY_DATABASE_URL":dsn,
                           "JKC_MODULES_DATABASE_URL":dsn, "JKC_ROLE":role}
                    result = db.run([program], env=env, check=False, timeout=5)
                    self.assertEqual(result.returncode, 2)
                    self.assertIn("startup failed", result.stderr)
                    self.assertNotIn("database unavailable", result.stderr)
                    self.assertFalse(result.stdout)

    def test_origin_configuration_is_explicit_per_process(self):
        if PROFILE == "identity":
            fixture = isolated_accounts(role="identity",enabled=False,port=28099)
            route = "/api/v1/auth/capabilities"
        else:
            fixture = local_market(port=28099)
            route = "/api/v1/funds/160001"
        with fixture as api:
            options = (identity_env(api.box,role="identity",enabled=False)
                       if PROFILE=="identity" else {})
            for origin in ORIGINS:
                result = api.request(route,headers={"Origin":origin})
                self.assertEqual(result.status, 200)
                self.assertEqual(result.headers["access-control-allow-origin"], origin)
            api.stop()
            api.start(env={**options,"JKC_PUBLIC_ORIGINS":""})
            self.assertEqual(api.request(route).status,200)
            denied = api.request(route,headers={"Origin":ORIGINS[0]})
            self.assertEqual(denied.status,403)
            self.assertNotIn("access-control-allow-origin",denied.headers)
            api.stop()
            for invalid in ("*", "http://www.example.invalid", ORIGINS[0]+"/", ",".join(ORIGINS*2)):
                with self.subTest(value=invalid):
                    try:
                        with self.assertRaises(RuntimeError):
                            api.start(env={**options,"JKC_PUBLIC_ORIGINS":invalid})
                        self.assertEqual(api.proc.returncode,2)
                    finally:
                        api.stop()
            api.start(env={**options,"JKC_PUBLIC_ORIGINS":ORIGINS[1]})
            self.assertEqual(api.request(route,headers={"Origin":ORIGINS[0]}).status,403)
            self.assertEqual(api.request(route,headers={"Origin":ORIGINS[1]}).status,200)

    def test_isolation_and_port_collision(self):
        # Keep the preferred address deliberately occupied. The harness must not
        # read, write, or stop anything on that socket, including as a health probe.
        with socket.socket() as guard:
            guard.bind((HOST,0))
            guard.listen(1)
            guard.setblocking(False)
            preferred = guard.getsockname()[1]
            if PROFILE == "identity":
                fixture = isolated_accounts(role="identity", enabled=False, port=preferred)
                absent = ["funds","assets","data/batch","stream","formulas","alerts","modules/capabilities"]
            else:
                fixture = local_market(port=preferred)
                absent = ["auth/me","settings","watchlist","formulas","alerts","modules/capabilities"]
            with fixture as api:
                self.assertNotEqual(api.port, preferred)
                status = api.request("/readyz")
                self.assertEqual(status.status, 200)
                data = status.json()
                self.assertEqual(data["status"], "ok")
                health = api.request("/api/v1/health")
                self.assertEqual(health.status, 200)
                self.assertIn("no-store", health.headers.get("cache-control", ""))
                self.assertEqual(health.json()["code"], 0)
                self.assertEqual(health.json()["data"], data)
                self.assertIs(data["identity" if PROFILE=="identity" else "market"], True)
                self.assertNotIn("market" if PROFILE=="identity" else "identity", data)
                self.assertNotIn("modules", data)
                for path in absent:
                    self.assertEqual(api.request("/api/v1/"+path).status, 404, path)
                if PROFILE=="identity":
                    self.assertEqual(api.box.sql("SELECT count(*) FROM pg_roles WHERE rolname='qa_reader'"),"0")
                    for db in ("postgres", ID_DB):
                        self.assertEqual(api.box.sql("""
                          SELECT count(*) FROM pg_tables WHERE schemaname IN ('public','jkc_modules')
                        """, db), "0")
                else:
                    self.assertEqual(api.public_boundaries["user_tables"],0)
            with self.assertRaises(BlockingIOError):
                guard.accept()


if PROFILE != "market" and os.environ.get("JKC_TEST_HAS_IDENTITY","1")=="1":
    class Publication(unittest.TestCase):
        def test_identity_only_grants_and_cutover(self):
            with isolated_accounts(role="identity", port=28096) as service:
                user = Client(service)
                user.sign_up()
                self.assertEqual(service.request("/readyz").status, 200)
                service.box.sql("DELETE FROM jkc_identity.import_state",db=ID_DB)
                self.assertEqual(service.request("/healthz").status, 200)
                self.assertEqual(service.request("/readyz").status, 503)
                self.assertEqual(service.request("/api/v1/health").status, 503)
                user.call("auth/capabilities",expect=503)
                user.call("watchlist",expect=503)
                service.box.sql("""
                   INSERT INTO jkc_identity.import_state(revision,sealed)
                   VALUES(sha256('local-only'::bytea),false)
                """,db=ID_DB)
                self.assertEqual(service.request("/healthz").status, 200)
                self.assertEqual(service.request("/readyz").status, 503)
                user.call("auth/me",expect=503)
                user.call("watchlist",expect=503)
                service.box.sql("UPDATE jkc_identity.import_state SET sealed=true",db=ID_DB)
                self.assertEqual(service.request("/readyz").status, 200)
                user.call("auth/me")
                self.assertEqual(user.call("watchlist"),[])


if __name__=="__main__":
    unittest.main()
