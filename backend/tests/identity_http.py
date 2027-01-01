"""Independent, synthetic account fixtures. Uses a separate private PG database.
Verification and recovery links stay entirely in process. No real mail is sent.
"""
from __future__ import annotations
from contextlib import contextmanager
from hashlib import sha256
import re
import secrets

from isolation import ROOT
from market_http import LocalMarket, Sandbox, schema, seed_http

ID_DB = "qa_accounts"
ID_ROLE = "qa_identity"


def install_identity(box, *, with_market=True, published=False):
    box.sql(f"CREATE DATABASE {ID_DB}")
    box.sql(f"""CREATE ROLE {ID_ROLE} LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE CONNECTION LIMIT 3;
       REVOKE CONNECT ON DATABASE postgres FROM PUBLIC;
       REVOKE CONNECT ON DATABASE {ID_DB} FROM PUBLIC;
       GRANT CONNECT ON DATABASE {ID_DB} TO {ID_ROLE};
    """)
    if with_market:
        box.sql("GRANT CONNECT ON DATABASE postgres TO qa_reader")
    box.schema("identity/schema.sql",db=ID_DB)
    box.sql("""
        REVOKE CREATE ON SCHEMA public FROM PUBLIC;
        CREATE ROLE qa_outbox NOLOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
        CREATE ROLE qa_import NOLOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;
    """, db=ID_DB)
    if published:
        box.sql("INSERT INTO jkc_identity.import_state(revision,sealed) VALUES(sha256('fixture'::bytea),true)",db=ID_DB)
    # Exercise the actual deploy ACL, not a hand-maintained superset of privileges.
    box.run([box.cli, "-X", "-q", "-v", "ON_ERROR_STOP=1", "-d", ID_DB,
             "-v", f"api_role={ID_ROLE}", "-v", "mail_role=qa_outbox",
             "-v", "import_role=qa_import"],
            text=(ROOT / "identity/grants.sql").read_text(encoding="utf8"))


def identity_env(box,role="combined",enabled=True):
    return {"JKC_IDENTITY_DATABASE_URL":box.dsn(ID_ROLE,ID_DB),
            "JKC_ROLE":role,"JKC_IDENTITY_POOL":"2","JKC_IDENTITY_AVATARS":"1",
            "JKC_IDENTITY_MAIL":str(int(enabled)),"JKC_IDENTITY_SIGNUP":str(int(enabled))}


def mailbox_ready(box):
    box.sql("""INSERT INTO jkc_identity.mail_health(singleton,observed_at) VALUES(true,now())
        ON CONFLICT(singleton) DO UPDATE SET observed_at=clock_timestamp()""",db=ID_DB)


def local_message(box,kind,address):
    """A test-only mailer, handing a new one-use value directly to its synthetic recipient."""
    if not re.fullmatch(r"[a-z0-9]{1,28}@example\.invalid",address):
        raise ValueError("only disposable test addresses")
    if kind=="verify":
        source="enrollment"
        where=f"email='{address}'"
    elif kind=="reset":
        source="recovery"
        where=f"account_id IN (SELECT id FROM jkc_identity.accounts WHERE email='{address}')"
    else:
        raise ValueError("unsupported local mail purpose")
    value=secrets.token_hex(32)
    fingerprint=sha256(value.encode("ascii")).hexdigest()
    updated=box.sql(f"""WITH delivered AS (
        UPDATE jkc_identity.{source} SET digest=decode('{fingerprint}','hex'),
               expires_at=clock_timestamp()+interval '3 minutes'
         WHERE digest IS NULL AND {where} RETURNING 1)
      SELECT count(*) FROM delivered""",db=ID_DB)
    if updated!="1":
        raise RuntimeError("expected a single pending synthetic delivery")
    return value


@contextmanager
def isolated_accounts(*,role="combined",enabled=True,port=28088):
    with Sandbox() as db:
        if role == "combined":
            schema(db)
            seed_http(db)
        elif role != "identity":
            raise ValueError("unexpected test service")
        install_identity(db, with_market=role == "combined", published=True)
        if enabled:
            mailbox_ready(db)
        server=LocalMarket(db,port)
        try:
            server.start(env=identity_env(db,role,enabled))
            yield server
        finally:
            server.stop()
