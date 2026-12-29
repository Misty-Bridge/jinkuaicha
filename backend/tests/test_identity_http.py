"""Account life cycle over the same C++ HTTP port as a synthetic website."""
from __future__ import annotations
import json
import os
import secrets
import struct
import unittest
import zlib

from identity_http import ID_DB,ID_ROLE,identity_env,isolated_accounts,local_message,mailbox_ready
from market_http import ORIGINS
from public_contract import ok

V1="/api/v1/"


def png():
    def chunk(name,body):
        return struct.pack(">I",len(body))+name+body+struct.pack(">I",zlib.crc32(name+body))
    return (b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",struct.pack(">2I5B",2,2,8,2,0,0,0))+
            chunk(b"IDAT",zlib.compress((b"\0"+bytes([16,70,120])*2)*2))+chunk(b"IEND",b""))


class Client:
    def __init__(self,api):
        self.api=api
        self.address=secrets.token_hex(8)+"@example.invalid"
        self.password=secrets.token_urlsafe(22)
        self.session=None

    def call(self,path,method="GET",body=None,*,expect=200,anonymous=False):
        headers={"Accept":"application/json","Origin":ORIGINS[0]}
        if self.session and not anonymous:
            headers["Authorization"]="Bearer "+self.session
        if body is not None:
            if isinstance(body,bytes):
                headers["Content-Type"]="image/png"
            else:
                body=json.dumps(body).encode()
                headers["Content-Type"]="application/json"
        r=self.api.request(V1+path,method=method,headers=headers,body=body)
        if r.status!=expect:
            route=path.split("?")[0]
            if route.startswith("admin/users/"):
                route="admin/users/{id}"
            raise AssertionError(f"{method} {route} HTTP {r.status}, expected {expect}")
        if ("no-store" not in r.headers.get("cache-control","") or
                r.headers.get("access-control-allow-origin")!=ORIGINS[0]):
            raise AssertionError("unexpected response sharing policy")
        if expect>=400:
            if r.json().get("code")==0:
                raise AssertionError("false success")
            return None
        if path=="auth/avatar" and method=="GET":
            if r.headers.get("content-type")!="image/png":
                raise AssertionError("unexpected avatar media type")
            return r.body
        return ok(r.json())

    def sign_up(self):
        mailbox_ready(self.api.box)
        res=self.call("auth/register","POST",dict(email=self.address,password=self.password))
        if res.get("verification_required") is not True:
            raise AssertionError("verification required")
        link=local_message(self.api.box,"verify",self.address)
        verified=self.call("auth/verify","POST",dict(token=link,password=self.password))
        if not verified.get("verified"):
            raise AssertionError("verification failed")
        self.login()

    def login(self):
        r=self.call("auth/login","POST",dict(email=self.address,password=self.password),anonymous=True)
        if not r.get("token") or r["user"]["email"]!=self.address:
            raise AssertionError("login did not bind the synthetic profile")
        self.session=r["token"]


class Accounts(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.identity_only = os.environ.get("JKC_TEST_PROFILE") == "identity"
        local=isolated_accounts(role="identity" if cls.identity_only else "combined")
        cls.api=local.__enter__()
        cls.addClassCleanup(local.__exit__,None,None,None)

    def test_database_boundaries(self):
        db=self.api.box
        if self.identity_only:
            self.assertEqual(db.sql("SELECT count(*) FROM pg_roles WHERE rolname='qa_reader'"), "0")
            for name in ("postgres",ID_DB):
                self.assertEqual(db.sql("SELECT to_regclass('public.fund_daily') IS NULL",name),"t")
        else:
            self.assertEqual(db.sql(f"SELECT has_database_privilege('qa_reader','{ID_DB}','CONNECT')"),"f")
        self.assertEqual(db.sql(f"SELECT has_database_privilege('{ID_ROLE}','postgres','CONNECT')"),"f")
        self.assertEqual(db.sql("SELECT count(*) FROM pg_namespace WHERE nspname='jkc_identity'"),"0")
        status=Client(self.api).call("auth/capabilities")
        self.assertTrue(status["registration"])
        self.assertTrue(status["recovery"])

    def test_profile_switch_logout_and_cross_user_watchlist(self):
        first,second=Client(self.api),Client(self.api)
        first.sign_up()
        second.sign_up()
        first.call("auth/me","PATCH",dict(nickname="合成甲"))
        self.assertEqual(first.call("auth/me")["nickname"],"合成甲")
        self.assertNotEqual(second.call("auth/me")["nickname"],"合成甲")
        prefs=dict(dark_mode="dark",page_size=50,show_suspended=True,
                   default_page="etf",columns_config=["price","premium_rate"])
        first.call("settings","PUT",prefs)
        self.assertEqual(first.call("settings"),prefs)
        self.assertNotEqual(second.call("settings"),prefs)
        for user,code in ((first,"160001"),(second,"511764")):
            self.assertEqual(user.call("watchlist"),[])
            self.assertTrue(user.call("watchlist","POST",dict(fund_code=code))["added"])
            self.assertFalse(user.call("watchlist","POST",dict(fund_code=code))["added"])
        for user,code in ((first,"160001"),(second,"511764")):
            self.assertEqual(user.call("watchlist"),[dict(fund_code=code)])
            if self.identity_only:
                user.call("funds?filter_mode=watchlist", expect=404)
            else:
                chosen=user.call("funds?filter_mode=watchlist")
                self.assertEqual([row["code"] for row in chosen],[code])
        first.call("auth/logout","POST")  # Accept the browser's empty POST.
        first.call("auth/me",expect=401)
        first.login()
        self.assertEqual(first.call("settings"),prefs)
        self.assertEqual(first.call("watchlist"),[dict(fund_code="160001")])
        first.call("watchlist/160001","DELETE")
        self.assertEqual(first.call("watchlist"),[])
        self.assertEqual(second.call("watchlist"),[dict(fund_code="511764")])

    def test_password_recovery_and_shutdown(self):
        client=Client(self.api)
        client.sign_up()
        client.call("watchlist","POST",dict(fund_code="160003"))
        mailbox_ready(self.api.box)
        client.call("auth/recover","POST",dict(email=client.address),anonymous=True)
        link=local_message(self.api.box,"reset",client.address)
        new=secrets.token_urlsafe(20)
        self.assertTrue(client.call("auth/reset","POST",dict(token=link,password=new),anonymous=True)["reset"])
        client.call("auth/me",expect=401)
        client.password=new
        client.login()
        self.assertEqual(client.call("watchlist"),[dict(fund_code="160003")])
        updated=secrets.token_urlsafe(21)
        client.call("auth/password","POST",dict(current_password=client.password,password=updated))
        client.call("auth/me",expect=401)
        client.password=updated
        client.login()
        client.call("auth/close","POST",dict(current_password=client.password,confirm=True))
        client.call("auth/me",expect=401)

    def test_disabled_and_expired(self):
        for action in ("disabled","expired"):
            with self.subTest(action=action):
                c=Client(self.api)
                c.sign_up()
                uid=c.call("auth/me")["id"]
                if action=="disabled":
                    self.api.box.sql(f"UPDATE jkc_identity.accounts SET state='banned' WHERE id='{uid}'",ID_DB)
                else:
                    self.api.box.sql(f"UPDATE jkc_identity.sessions SET expires_at=now() WHERE account_id='{uid}'",ID_DB)
                for path in ("auth/me","watchlist","settings"):
                    c.call(path,expect=401)
                if self.identity_only:
                    c.call("funds?filter_mode=watchlist", expect=404)
                    c.call("funds/160001", anonymous=True, expect=404)
                else:
                    c.call("funds?filter_mode=watchlist", expect=401)
                    self.assertEqual(c.call("funds/160001",anonymous=True)["code"],"160001")

    def test_avatar_and_new_session(self):
        c=Client(self.api)
        c.sign_up()
        self.assertTrue(c.call("auth/capabilities")["avatars"])
        self.assertTrue(c.call("auth/avatar","PUT",png())["has_avatar"])
        c.call("auth/logout","POST")
        c.login()
        self.assertTrue(c.call("auth/me")["has_avatar"])
        self.assertTrue(c.call("auth/avatar").startswith(b"\x89PNG\r\n\x1a\n"))

    def test_available_after_restart(self):
        c=Client(self.api)
        c.sign_up()
        c.call("watchlist","POST",dict(fund_code="160001"))
        self.api.stop()
        role = "identity" if self.identity_only else "combined"
        self.api.start(env=identity_env(self.api.box, role=role))
        self.assertEqual(c.call("watchlist"),[dict(fund_code="160001")])

    def test_throttle_pruning_requires_delete_even_without_expired_rows(self):
        # The live service attempts retirement before the counter upsert.
        db=self.api.box
        mailbox_ready(db)
        c=Client(self.api)
        self.assertEqual(db.sql("""SELECT current_user,rolsuper,rolcreaterole,rolcreatedb,
           (SELECT relowner=r.oid FROM pg_class WHERE oid='jkc_identity.throttle'::regclass)
           FROM pg_roles r WHERE rolname=current_user""",ID_DB,user=ID_ROLE),"qa_identity|f|f|f|f")
        before=db.sql("SELECT count(*) FROM jkc_identity.enrollment",ID_DB)
        db.sql(f"REVOKE DELETE ON jkc_identity.throttle FROM {ID_ROLE}",ID_DB)
        try:
            c.call("auth/register","POST",dict(email=c.address,password=c.password),expect=503)
            self.assertEqual(db.sql("SELECT count(*) FROM jkc_identity.enrollment",ID_DB),before)
        finally:
            db.sql(f"GRANT DELETE ON jkc_identity.throttle TO {ID_ROLE}",ID_DB)
        self.assertTrue(c.call("auth/register","POST",dict(email=c.address,password=c.password))
                        ["verification_required"])
        self.assertEqual(int(db.sql("SELECT count(*) FROM jkc_identity.enrollment",ID_DB)),int(before)+1)

    def test_registration_stays_closed_without_delivery(self):
        c=Client(self.api)
        try:
            self.api.box.sql("UPDATE jkc_identity.mail_health SET observed_at=now()-interval '1 hour'",ID_DB)
            cap=c.call("auth/capabilities")
            self.assertFalse(cap["registration"] or cap["recovery"])
            c.call("auth/register","POST",dict(email=c.address,password=c.password),expect=503)
        finally:
            mailbox_ready(self.api.box)


class IsolatedRole(unittest.TestCase):
    def test_identity_only_is_closed_by_default(self):
        with isolated_accounts(enabled=False,role="identity") as service:
            c=Client(service)
            self.assertFalse(c.call("auth/capabilities")["registration"])
            c.call("auth/register","POST",dict(email=c.address,password=c.password),expect=403)
            c.call("funds",expect=404)


if __name__=="__main__":
    unittest.main(verbosity=2)
