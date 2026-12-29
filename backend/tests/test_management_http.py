"""Administrative account changes against disposable local accounts only."""
from __future__ import annotations

import unittest

from identity_http import ID_DB, identity_env, isolated_accounts
from test_identity_http import Client


class Management(unittest.TestCase):
    def test_opt_in_administration_revokes_all_target_sessions(self):
        with isolated_accounts(role="identity", port=28091) as api:
            operator, member = Client(api), Client(api)
            operator.sign_up()
            member.sign_up()
            member.call("auth/me", "PUT", {"nickname": "合成乙"})
            profile = member.call("auth/me")
            self.assertEqual(profile["nickname"], "合成乙")
            target = profile["id"]
            actor = operator.call("auth/me")["id"]
            path = "admin/users/" + target
            change = dict(action="ban", current_password=operator.password)
            member.call("admin/users", expect=403)
            operator.call(path, "POST", change, expect=403)
            # The controller seeds one synthetic operator. All API calls use the granted role.
            api.box.sql(f"UPDATE jkc_identity.accounts SET role='admin' WHERE id='{actor}'", db=ID_DB)
            self.assertFalse(operator.call("auth/capabilities")["management"])
            operator.call(path, "POST", change, expect=503)
            member.call("auth/me")
            api.stop()
            options = identity_env(api.box, role="identity")
            options["JKC_IDENTITY_ADMIN_WRITE"] = "1"
            api.start(env=options)
            self.assertTrue(operator.call("auth/capabilities")["management"])
            directory = operator.call("admin/users")
            self.assertEqual(len(directory), 2)
            for row in directory:
                self.assertEqual(set(row), {"id", "role", "state", "nickname", "created_at", "last_login"})
            operator.call("admin/users/"+actor, "POST", change, expect=403)
            member.call("watchlist","POST",dict(fund_code="160001"))
            saved = member.session
            member.login()
            # Management needs both the process flag and one additional column grant.
            # A rejected attempt must leave the account and live sessions untouched.
            operator.call(path, "POST", change, expect=503)
            self.assertEqual(member.call("auth/me")["id"], target)
            api.box.sql("GRANT UPDATE(role) ON jkc_identity.accounts TO qa_identity", db=ID_DB)
            result = operator.call(path, "POST", change)
            self.assertTrue(result["revoked"])
            self.assertEqual(result["state"], "banned")
            member.call("auth/me", expect=401)
            member.session = saved
            member.call("watchlist", expect=401)
            self.assertEqual(operator.call(path, "POST", {**change, "action": "unban"})["state"], "active")
            member.call("auth/me", expect=401)
            member.login()
            self.assertEqual(member.call("watchlist"), [{"fund_code":"160001"}])


if __name__ == "__main__":
    unittest.main()
