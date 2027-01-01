"""Independent HTTP regression using separate market, account and module databases.

The account writer never connects to the other databases. The module process can
only ask the account DB whether an active, unexpired session has a given role.
External delivery, periodic evaluation and administrative writes stay disabled.
"""
from __future__ import annotations

from contextlib import contextmanager
from concurrent.futures import ThreadPoolExecutor
import json
import unittest

from identity_http import ID_DB, identity_env, install_identity
from isolation import Sandbox
from market_http import LocalMarket, schema, seed_http, service_grants
from test_identity_http import Client


def install_rules(box):
    box.sql("""
        CREATE ROLE qa_verify LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE CONNECTION LIMIT 2;
        CREATE ROLE qa_rules LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE CONNECTION LIMIT 2;
        ALTER ROLE qa_verify SET default_transaction_read_only TO on;
        CREATE DATABASE qa_modules;
        REVOKE CONNECT ON DATABASE qa_modules FROM PUBLIC;
        GRANT CONNECT ON DATABASE qa_modules TO qa_rules;
        GRANT CONNECT ON DATABASE qa_accounts TO qa_verify;
        CREATE ROLE qa_observer LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE CONNECTION LIMIT 4;
        ALTER ROLE qa_observer SET default_transaction_read_only TO on;
        GRANT CONNECT ON DATABASE postgres TO qa_observer;
        REVOKE CREATE,TEMPORARY ON DATABASE qa_modules FROM PUBLIC;
        REVOKE CREATE,TEMPORARY ON DATABASE qa_accounts FROM PUBLIC;
    """)
    box.schema("storage/modules.sql", db="qa_modules")
    box.sql("REVOKE CREATE ON SCHEMA public FROM PUBLIC", db="qa_modules")
    service_grants(box, "postgres", "observer", "qa_observer")
    service_grants(box, ID_DB, "verifier", "qa_verify")
    service_grants(box, "qa_modules", "rules", "qa_rules")


@contextmanager
def split_services():
    with Sandbox() as box:
        schema(box)
        seed_http(box)
        install_identity(box,published=True)
        install_rules(box)
        identity = LocalMarket(box, port=28092)
        rules = LocalMarket(box, port=28093)
        try:
            identity.start(env=identity_env(box, role="identity"))
            rules.start(env={
                **box.runtime("qa_observer"),
                "JKC_ROLE": "modules",
                "JKC_REDIS_SOCKET": str(box.socket),
                "JKC_IDENTITY_DATABASE_URL": box.dsn("qa_verify", ID_DB),
                "JKC_MODULES_DATABASE_URL": box.dsn("qa_rules", "qa_modules"),
            })
            yield identity, rules
        finally:
            rules.stop()
            identity.stop()


def subscriber(identity, rules, admin=False):
    """One real signup/password-verification flow on the private account service."""
    member = Client(identity)
    member.sign_up()
    if admin:
        user = member.call("auth/me")["id"]
        identity.box.sql(f"UPDATE jkc_identity.accounts SET role='admin' WHERE id='{user}'", db=ID_DB)
    member.api = rules
    return member


class Modules(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        local = split_services()
        cls.identity, cls.rules = local.__enter__()
        cls.addClassCleanup(local.__exit__, None, None, None)

    def new(self, admin=False):
        return subscriber(self.identity, self.rules, admin)

    def test_minimal_identity_role_and_split(self):
        db = self.rules.box
        self.assertEqual(db.sql("""
          SELECT has_column_privilege('qa_verify','jkc_identity.accounts','email','SELECT'),
                 has_column_privilege('qa_verify','jkc_identity.accounts','nickname','SELECT'),
                 has_column_privilege('qa_verify','jkc_identity.accounts','password_hash','SELECT'),
                 has_column_privilege('qa_verify','jkc_identity.accounts','role','UPDATE')
        """, db=ID_DB), "f|f|f|f")
        self.assertEqual(db.sql("""
          SELECT has_database_privilege('qa_rules','qa_accounts','CONNECT'),
                 has_database_privilege('qa_identity','qa_modules','CONNECT'),
                 has_database_privilege('qa_verify','postgres','CONNECT'),
                 has_database_privilege('qa_reader','qa_modules','CONNECT')
        """), "f|f|f|f")
        for path in ("funds", "auth/me", "watchlist"):
            self.assertEqual(self.rules.request("/api/v1/"+path).status, 404)
        self.assertEqual(self.identity.request("/api/v1/formulas").status, 404)
        member = self.new()
        member.call("modules/capabilities", anonymous=True, expect=401)
        self.assertEqual(member.call("modules/capabilities"), {
            "formulas": True, "alerts": True, "evaluation": False, "outbound": False, "admin": False,
        })

    def test_version_groups_conflict_and_dependency(self):
        a, b = self.new(), self.new()
        group = a.call("formulas/groups", "POST", {"name": "沪深场内", "sort_order": 4})
        gid = group["id"]
        group_path = f"formulas/groups/{gid}"
        a.call(group_path, "PUT", {"description": "合成"})
        self.assertEqual(a.call("formulas/groups")[0]["description"], "合成")
        self.assertEqual(b.call("formulas/groups"), [])
        b.call(group_path, "DELETE", expect=404)
        fields = dict(name="diff", expression="premium_rate * 2", group_id=gid)
        b.call("formulas", "POST", fields, expect=404)
        formula = a.call("formulas", "POST", fields)
        path = "formulas/" + str(formula["id"])
        self.assertEqual(a.call(path)["version"], 1)
        b.call(path, expect=404)
        b.call(path+"?version=1", "PUT", {"sort_order": 9}, expect=404)
        b.call(path, "DELETE", expect=404)
        self.assertEqual(b.call("formulas"), [])
        a.call(path, "PUT", {"description":"new"}, expect=422)
        a.call(path+"?version=1", "PUT", {"description":"new"})
        a.call(path+"?version=1", "PUT", {"description":"old"}, expect=409)
        result = a.call(path)
        self.assertEqual((result["description"], result["expression"], result["version"]),
                         ("new", fields["expression"], 2))
        linked = a.call("formulas", "POST", dict(name="nested", expression="abs(diff)"))
        other = "formulas/" + str(linked["id"])
        a.call(path+"?version=2", "PUT", {"expression":"nested + 1"}, expect=422)
        a.call(path, "DELETE", expect=422)
        a.call(group_path, "DELETE")
        result = a.call(path)
        self.assertIsNone(result["group_id"])
        self.assertEqual(result["version"], 3)
        self.assertEqual(result["expression"], fields["expression"])
        self.assertEqual(len(a.call("formulas")), 2)
        a.call(other, "DELETE")
        a.call(path, "DELETE")
        self.assertEqual(a.call("formulas"), [])

    def test_evaluation_distinguishes_zero_unknown_and_stale(self):
        member = self.new()
        member.call("formulas", "POST", dict(name="diff", expression="premium_rate * 2"))
        member.call("formulas", "POST", dict(name="gain", expression="abs(diff)"))
        member.call("formulas", "POST", dict(name="ratio", expression="1 / diff"))
        member.call("formulas", "POST", dict(name="below", expression="diff < 0"))
        path = "formulas/evaluate"
        member.call(path, "POST", {"codes":[]}, expect=422)
        member.call(path, "POST", {"codes":["160001"]*201}, expect=422)
        result = member.call(path, "POST", {"codes":["160001","160003","160009","160003"]})
        self.assertEqual(set(result), {"160001","160003","160009"})
        self.assertEqual(result["160001"]["diff"], 0)
        self.assertIsNone(result["160001"]["ratio"])
        self.assertIs(result["160001"]["below"], False)
        self.assertAlmostEqual(result["160003"]["diff"], -2.48, places=7)
        self.assertAlmostEqual(result["160003"]["gain"], 2.48, places=7)
        self.assertIs(result["160003"]["below"], True)
        self.assertTrue(all(item is None for item in result["160009"].values()))

    def test_simultaneous_changes_one_visible_revision(self):
        member = self.new()
        row = member.call("formulas", "POST", dict(name="diff", expression="price - nav"))
        path = "/api/v1/formulas/" + str(row["id"])
        headers = {"Content-Type":"application/json", "Authorization":"Bearer " + member.session}

        def change(i):
            body = json.dumps(dict(sort_order=i)).encode()
            return self.rules.request(path+"?version=1", method="PUT", body=body, headers=headers).status

        with ThreadPoolExecutor(max_workers=2) as pool:
            codes = list(pool.map(change, (8,9)))
        self.assertEqual(sorted(codes), [200,409])
        current = member.call("formulas")[0]
        self.assertEqual(current["sort_order"], 8 + codes.index(200))
        self.assertEqual(current["version"], 2)

    def test_alerts_are_inert_scoped_and_idempotent(self):
        member, other = self.new(), self.new()
        target = dict(name="合成", fund_code="160003",
                      condition=dict(op="and", conditions=[dict(field="premium_rate", op="<", value=0)]))
        member.call("alerts", "POST", {**target,"email":"qa@example.invalid"}, expect=503)
        self.assertEqual(member.call("alerts"), [])
        record = member.call("alerts", "POST", target)
        self.assertNotIn("user_id",record)
        self.assertEqual(record["condition"], target["condition"])
        self.assertEqual(other.call("alerts"), [])
        path = "alerts/" + str(record["id"])
        other.call(path+"/toggle", "PUT", {"is_active":False}, expect=404)
        other.call(path, "DELETE", expect=404)
        self.assertTrue(member.call("alerts")[0]["is_active"])
        for _ in range(2):
            updated = member.call(path+"/toggle", "PUT", {"is_active":False})
            self.assertEqual(updated["version"], 2)
            self.assertFalse(updated["is_active"])
        self.assertEqual(member.call("alerts/events"), [])
        self.rules.box.sql("""
          INSERT INTO jkc_modules.alert_event(rule_id,user_id,version,code,price_date,source_kind)
          SELECT id,user_id,version,fund_code,'2026-12-29','closing' FROM jkc_modules.alert
        """, db="qa_modules")
        self.assertEqual(other.call("alerts/events"), [])
        history = member.call("alerts/events")
        self.assertEqual(len(history), 1)
        self.assertNotIn("user_id", history[0])
        self.assertEqual(history[0]["code"], "160003")
        member.call(path, "DELETE")
        self.assertEqual(member.call("alerts/events"), [])

    def test_permission_changes_apply_across_instances(self):
        member = self.new()
        member.call("formulas")
        member.api = self.identity
        member.call("auth/logout", "POST")
        member.api = self.rules
        member.call("formulas", expect=401)
        member.call("alerts", expect=401)

    def test_only_admin_gets_bounded_diagnostics(self):
        regular, operator = self.new(), self.new(admin=True)
        for path in ("diagnostics", "admin/monitor", "admin/audit-log", "admin/diagnose/db",
                     "admin/diagnose/fetcher","admin/diagnose/queue","admin/diagnose/redis",
                     "admin/diagnose/fund?code=160003"):
            regular.call(path, expect=403)
        self.assertTrue(operator.call("modules/capabilities")["admin"])
        self.assertFalse(operator.call("diagnostics")["outbound"])
        self.assertEqual(operator.call("admin/monitor")["evaluation"]["enabled"], False)
        self.assertEqual(operator.call("admin/diagnose/db")["database"], "ok")
        self.assertEqual(operator.call("admin/diagnose/fetcher"), [])
        self.assertEqual(operator.call("admin/diagnose/queue")["running"], 0)
        self.assertEqual(operator.call("admin/diagnose/redis"), {"redis":"ok"})
        self.assertEqual(operator.call("admin/diagnose/fund?code=160003")["code"], "160003")
        for action in ("cache-clear", "mv-refresh"):
            path = "admin/ops/"+action
            regular.call(path, "POST", expect=403)
            operator.call(path, "POST", expect=503)
        audit = operator.call("admin/audit-log")
        self.assertEqual({(row["action"],row["status"]) for row in audit},
                         {("cache-clear","disabled"),("mv-refresh","disabled")})
        self.assertTrue(all(set(row)=={"id","action","status","created_at"} for row in audit))
        self.assertEqual(self.rules.request("/api/v1/admin/exec", method="POST").status, 404)


    def test_publication_gate_and_deactivated_identity(self):
        user = self.new()
        user.api = self.identity
        uid = user.call("auth/me")["id"]
        user.api = self.rules
        user.call("formulas")
        db = self.rules.box
        db.sql("DELETE FROM jkc_identity.import_state",db=ID_DB)
        self.assertEqual(self.rules.request("/readyz").status, 503)
        user.call("formulas", expect=503)
        db.sql("""
            INSERT INTO jkc_identity.import_state(revision,sealed)
            VALUES(sha256('synthetic-staging'::bytea),false)
        """, db=ID_DB)
        try:
            self.assertEqual(self.rules.request("/healthz").status, 200)
            self.assertEqual(self.rules.request("/readyz").status, 503)
            user.call("formulas", expect=503)
        finally:
            db.sql("UPDATE jkc_identity.import_state SET sealed=true", db=ID_DB)
        self.assertEqual(self.rules.request("/readyz").status, 200)
        user.call("formulas")
        db.sql(f"UPDATE jkc_identity.accounts SET state='banned' WHERE id='{uid}'", db=ID_DB)
        user.call("alerts", expect=401)
        user.call("formulas", "POST", dict(name="empty", expression="price"), expect=401)
        self.assertEqual(db.sql(f"SELECT count(*) FROM jkc_modules.formula WHERE user_id='{uid}'",
                                db="qa_modules"), "0")


class LocalOperations(unittest.TestCase):
    def test_explicit_local_cache_and_view_roles(self):
        # The only enabled actions here target the synthetic process and its disposable
        # PG view. No arbitrary command runner, background evaluation or delivery.
        with Sandbox() as box:
            schema(box)
            seed_http(box)
            install_identity(box,published=True)
            install_rules(box)
            box.sql("""
               CREATE ROLE qa_refresh LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE CONNECTION LIMIT 1;
               GRANT CONNECT ON DATABASE postgres TO qa_refresh;
               GRANT SELECT(code,name) ON fund_info TO qa_refresh;
               GRANT CREATE ON SCHEMA public TO qa_refresh;
               SET ROLE qa_refresh;
               CREATE MATERIALIZED VIEW public.fund_snapshot AS SELECT code,name FROM fund_info;
               CREATE UNIQUE INDEX qa_refresh_code ON public.fund_snapshot(code);
               RESET ROLE;
               REVOKE CREATE ON SCHEMA public FROM qa_refresh;
            """)
            service = LocalMarket(box, port=28097)
            try:
                service.start(env={
                    **identity_env(box, role="combined"),
                    "JKC_MODULES_DATABASE_URL":box.dsn("qa_rules","qa_modules"),
                    "JKC_ADMIN_CACHE_CLEAR":"1",
                    "JKC_ADMIN_MV_REFRESH":"1",
                    "JKC_MAINTENANCE_DATABASE_URL":box.dsn("qa_refresh"),
                })
                regular = subscriber(service, service)
                actor = subscriber(service, service, admin=True)
                for action in ("cache-clear","mv-refresh"):
                    regular.call("admin/ops/"+action,"POST",expect=403)
                actor.call("admin/ops/cache-clear?pattern=other", "POST", expect=422)
                previous = regular.call("funds/160001")["name"]
                changed = "测试名称更新"
                box.sql(f"UPDATE fund_info SET name='{changed}' WHERE code='160001'")
                lookup = "SELECT name FROM public.fund_snapshot WHERE code='160001'"
                self.assertEqual(box.sql(lookup), previous)
                clear = actor.call("admin/ops/cache-clear","POST")
                self.assertEqual(clear, {"cleared":True,"scope":"local_public_market"})
                self.assertEqual(regular.call("funds/160001")["name"], changed)
                self.assertEqual(box.sql(lookup), previous)
                # PG14 REFRESH ... CONCURRENTLY creates a private comparison table.
                # A hardened DB must grant TEMP to the dedicated view owner only.
                actor.call("admin/ops/mv-refresh","POST",expect=503)
                self.assertEqual(box.sql(lookup), previous)
                box.sql("GRANT TEMPORARY ON DATABASE postgres TO qa_refresh")
                self.assertEqual(box.sql("""
                    SELECT has_database_privilege('qa_reader','postgres','TEMP'),
                           has_database_privilege('qa_observer','postgres','TEMP'),
                           has_database_privilege('qa_identity','qa_accounts','TEMP'),
                           has_database_privilege('qa_refresh','postgres','TEMP')
                """), "f|f|f|t")
                self.assertTrue(actor.call("admin/ops/mv-refresh","POST")["refreshed"])
                self.assertEqual(box.sql(lookup), changed)
                entries = actor.call("admin/audit-log")
                self.assertEqual(sorted((r["action"],r["status"]) for r in entries), [
                    ("cache-clear","completed"), ("cache-clear","requested"),
                    ("mv-refresh","completed"), ("mv-refresh","failed"),
                    ("mv-refresh","requested"), ("mv-refresh","requested")
                ])
            finally:
                service.stop()


if __name__ == "__main__":
    unittest.main()
