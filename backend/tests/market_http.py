"""Loopback-only C++ HTTP harness. Every PG cluster is private and disposable."""
from __future__ import annotations
from contextlib import closing, contextmanager
from dataclasses import dataclass
import errno
import hashlib
import http.client
import json
import os
from pathlib import Path
import socket
import time

from fixtures import MON, TUE, bundle, sql_json
from isolation import ROOT as BACKEND, Sandbox
from public_contract import decode, require

ROOT = "/api/v1/funds"
ORIGINS = ("https://www.example.invalid","https://example.invalid")
SIZES = {"lof":412,"etf":1764}
PORT = 28086
HOST = "127.0.0.1"
LOF = [str(160001+i) for i in range(SIZES["lof"])]
ETF = [str(510001+i) for i in range(SIZES["etf"])]


def list_path(mode):
    count = {"lof":600,"etf":2400}[mode]
    return f"{ROOT}?page=1&size={count}&filter_mode={mode}"


def service_grants(box, database, profile, role):
    """Apply exactly the shipped psql profile to an empty, locally created role."""
    if (database, profile, role) not in {
        ("postgres", "market", "qa_reader"),
        ("postgres", "observer", "qa_observer"),
        ("qa_accounts", "verifier", "qa_verify"),
        ("qa_modules", "rules", "qa_rules"),
    }:
        raise ValueError("unexpected QA profile")
    box.run([box.cli, "-X", "-q", "-v", "ON_ERROR_STOP=1", "-d", database,
             "-v", "profile="+profile, "-v", "target_role="+role],
            text=(BACKEND/"storage/service-grants.sql").read_text(encoding="utf8"))


def schema(db, *, public_only=False, worker_tables=True):
    if public_only:
        # Exercise the server with no account schema or legacy user/ops tables.
        ddl = (BACKEND/"storage/schema.sql").read_text(encoding="utf8")
        first = ddl.index("CREATE TABLE IF NOT EXISTS admin_audit_log (")
        after = ddl.index("CREATE TABLE IF NOT EXISTS fund_est_nav (", first)
        ddl = ddl[:first] + ddl[after:]
        ddl = "\n".join(line for line in ddl.splitlines()
                        if not line.startswith("CREATE INDEX IF NOT EXISTS idx_alerts_active "))
        db.sql(ddl)
    else:
        db.schema("storage/schema.sql")
    if worker_tables:
        db.schema("ingest/schema.sql")
    db.sql("""
       CREATE ROLE qa_reader LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE CONNECTION LIMIT 4;
       REVOKE CREATE ON SCHEMA public FROM PUBLIC;
       REVOKE CREATE,TEMPORARY ON DATABASE postgres FROM PUBLIC;
       ALTER ROLE qa_reader SET default_transaction_read_only TO on;
       ALTER ROLE qa_reader SET work_mem TO '4MB';
       ALTER TABLE fund_daily ALTER COLUMN suspension_status SET DEFAULT 'trading';
    """)
    service_grants(db, "postgres", "market", "qa_reader")


def public_boundaries(db):
    """Prove isolation against the actual runtime role and the server-side catalog."""
    data = json.loads(db.sql("""
      SELECT json_build_object(
        'role',current_user,'readonly',current_setting('transaction_read_only')='on',
        'admin',rolsuper OR rolcreaterole OR rolcreatedb OR rolbypassrls,
        'identity_databases',(SELECT count(*) FROM pg_database
                                WHERE datallowconn AND NOT datistemplate AND datname<>current_database()),
        'private_schemas',(SELECT count(*) FROM pg_namespace
                           WHERE nspname IN ('auth','jkc_identity','jkc_modules')),
        'user_tables',(SELECT count(*) FROM pg_tables WHERE schemaname='public' AND
                        tablename ~ '(^user_|^admin_|account|profile|session|watchlist|avatar|settings)'),
        'private_columns',(SELECT count(*) FROM pg_attribute a JOIN pg_class t ON t.oid=a.attrelid
                           WHERE relnamespace='public'::regnamespace AND NOT a.attisdropped AND
                           a.attname IN ('user_id','email','nickname','account_id','password_hash')),
        'can_create',has_schema_privilege('public','CREATE') OR
                     has_database_privilege(current_database(),'CREATE,TEMPORARY'),
        'writable',(SELECT count(*) FROM pg_class WHERE relnamespace='public'::regnamespace
                     AND relkind IN ('r','p','v') AND
                     has_table_privilege(oid,'INSERT,UPDATE,DELETE,TRUNCATE')))
      FROM pg_roles WHERE rolname=current_user
    """, user="qa_reader"))
    require(data == dict(role="qa_reader", readonly=True, admin=False, identity_databases=0,
                         private_schemas=0, user_tables=0, private_columns=0,
                         can_create=False, writable=0), "not isolated read-only public storage")
    return data


def seed_http(db, *, worker_tables=True):
    db.sql(f"""
       BEGIN;
       TRUNCATE trade_calendar,fund_category,fund_daily,fund_info,fund_fee,fund_est_nav,
          fund_holdings{",jkc_ingest_quote" if worker_tables else ""};
       INSERT INTO trade_calendar SELECT d::date, extract(isodow FROM d)<=5
          FROM generate_series(date '{TUE}'-14,date '{TUE}','1 day') d;
       INSERT INTO fund_category SELECT c,'LOF' FROM jsonb_array_elements_text({sql_json(LOF)}) c;
       INSERT INTO fund_category SELECT c,'ETF' FROM jsonb_array_elements_text({sql_json(ETF)}) c;
       INSERT INTO fund_info(code,name,market,fund_type,redeem_days,qdii_quota_status)
        SELECT code,'合成'||category||code,CASE WHEN category='ETF' THEN 'SH' ELSE 'SZ' END,
               '股票型',NULL,NULL FROM fund_category;
       UPDATE fund_info SET name='合成跨境QDII',fund_type='QDII' WHERE code='160003';
       INSERT INTO fund_fee(code,purchase_status,redeem_status,purchase_fee_rate,redemption_fee_rate)
        SELECT code,'open','open',0.10,0.20 FROM fund_category WHERE code!='160015';
       UPDATE fund_fee SET purchase_status='suspended' WHERE code='160002';
       UPDATE fund_fee SET purchase_fee_rate=NULL,redemption_fee_rate=NULL WHERE code='160004';
       INSERT INTO fund_daily(code,trade_date,volume,amount,close,nav,nav_type,nav_date,nav_source,data_source)
        SELECT code,trade_date,500,10000+code::int%47,1+(code::int%17-8)*0.01,1,'confirmed',
               trade_date,'lsjz','tencent_kline'
        FROM fund_category CROSS JOIN trade_calendar WHERE is_trading;
       UPDATE fund_daily SET close=1 WHERE code='160001';
       UPDATE fund_daily SET close=1.0123 WHERE code='160002';
       UPDATE fund_daily SET close=0.9876,nav=1,nav_date='{MON}'
          WHERE code='160003' AND trade_date='{TUE}';
       UPDATE fund_daily SET volume=0 WHERE code='160005' AND trade_date='{TUE}';
       UPDATE fund_daily SET data_source='akshare_qfq' WHERE code='160006' AND trade_date='{TUE}';
       UPDATE fund_daily SET suspension_status='suspended' WHERE code='160007' AND trade_date='{TUE}';
       UPDATE fund_daily SET nav_date=trade_date+1,nav=10 WHERE code='160008' AND trade_date='{TUE}';
       UPDATE fund_daily SET close=NULL,volume=NULL,amount=NULL,nav=1.4,data_source=NULL
          WHERE code='160009' AND trade_date='{TUE}';
       UPDATE fund_daily SET nav=NULL,nav_date=NULL WHERE code='160010';
       UPDATE fund_daily SET close=0 WHERE code='160011' AND trade_date='{TUE}';
       UPDATE fund_daily SET close=NULL,volume=0,amount=0,data_source='verified_zero',
            suspension_status='unknown',fetch_batch_id='qa-archive'
          WHERE code='160012' AND trade_date='{TUE}';
       UPDATE fund_daily SET data_source='qt_close',volume=NULL WHERE code='160013' AND trade_date='{TUE}';
       UPDATE fund_daily SET close=-1 WHERE code='160014' AND trade_date='{TUE}';
       UPDATE fund_daily SET volume=NULL WHERE code='160015' AND trade_date='{TUE}';
       UPDATE fund_daily SET nav=9,nav_type='estimated' WHERE code='160016' AND trade_date='{TUE}';
       UPDATE fund_daily SET close=1.0444,amount=999999999 WHERE code='511764' AND trade_date='{TUE}';
       UPDATE fund_daily SET close=0.7555 WHERE code='511763' AND trade_date='{TUE}';
       INSERT INTO fund_holdings(code,quarter,report_date,holdings)
         VALUES ('160001','2024Q3','2024-09-30','[{{"code":"600001","name":"合成持仓","weight":6.4}}]');
       -- Keep TUE as the last synthetic trading date. Subsequent days are
       -- explicitly closed in this fixture, never inferred by the reader.
       INSERT INTO trade_calendar(trade_date,is_trading)
         SELECT date '{TUE}'+n,false FROM generate_series(
             1,(transaction_timestamp() AT TIME ZONE 'Asia/Shanghai')::date-date '{TUE}') AS d(n);
       COMMIT;
       ANALYZE fund_category;
       ANALYZE fund_daily;
    """)


def accepted_close(db):
    # Leave a quote-only code with an explicit positive trade, next to a zero-turnover reference.
    from release_fixture import CLOSE_BATCH, release_close
    release_close(db, bundle(TUE, LOF + ETF, ["160012"], CLOSE_BATCH))


@dataclass
class Response:
    status: int
    headers: dict[str,str]
    body: bytes
    elapsed: float

    def json(self):
        require(self.headers.get("content-type","").lower().split(";")[0]=="application/json",
                "API must return JSON")
        return decode(self.body)


class LocalMarket:
    def __init__(self, box, port=PORT, program=None):
        self.box = box
        self.program = Path(program or os.environ["JKC_TEST_SERVER"]).resolve(strict=True)
        self.binary = hashlib.sha256(self.program.read_bytes()).hexdigest()
        self.proc = None
        self.port = port
        if not (1024 <= self.port <= 65535):
            raise ValueError("invalid test port")

    def start(self, *, env=None):
        if self.proc is not None:
            raise RuntimeError("API process already started")
        with socket.socket() as check:
            check.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
            try:
                check.bind((HOST,self.port))
            except OSError as error:
                if error.errno != errno.EADDRINUSE:
                    raise
                # Another independent CTest run may be using the preferred loopback port.
                # Never probe that service. Acquire a different address before launching.
                check.bind((HOST, 0))
                self.port = check.getsockname()[1]
        if env and env.get("JKC_ROLE") == "identity":
            # An identity-only binary must have no implicit market connection.
            settings = {**self.box.env, "PGUSER":"qa_identity", "PGDATABASE":"qa_accounts",
                        "JKC_PORT":str(self.port), "JKC_THREADS":"4"}
        else:
            settings = {**self.box.runtime("qa_reader"),"JKC_PORT":str(self.port),"JKC_THREADS":"4",
                        "JKC_DB_POOL":"4","JKC_ROLE":"market"}
        settings["JKC_PUBLIC_ORIGINS"] = ",".join(ORIGINS)
        if env:
            settings.update(env)
        self.proc = self.box.child([self.program],"api.log",settings)
        end=time.monotonic()+12
        while time.monotonic()<end:
            if self.proc.poll() is not None:
                raise RuntimeError("local HTTP application exited before readiness")
            try:
                if self.request("/healthz").status==200 and self.proc.poll() is None:
                    return
            except (OSError,http.client.HTTPException):
                pass
            time.sleep(.03)
        raise TimeoutError("local application did not start")

    def request(self, path, *, method="GET", headers=None, body=None):
        if self.proc is None or self.proc.poll() is not None:
            raise RuntimeError("local test service is not running")
        if not path.startswith("/") or path.startswith("//") or "\r" in path or "\n" in path:
            raise ValueError("only a local path is accepted")
        start=time.perf_counter()
        with closing(http.client.HTTPConnection(HOST,self.port,timeout=12)) as c:
            c.request(method,path,body=body,headers=headers or {})
            r=c.getresponse()
            data=r.read()
            return Response(r.status,{k.lower():v for k,v in r.getheaders()},data,
                            1000*(time.perf_counter()-start))

    def stop(self):
        self.box.stop(self.proc)
        self.proc = None


@contextmanager
def local_market(*, with_data=True, port=PORT, worker_tables=True):
    with Sandbox() as db:
        schema(db, public_only=True, worker_tables=worker_tables)
        proof = public_boundaries(db)
        if with_data:
            seed_http(db, worker_tables=worker_tables)
        service=LocalMarket(db,port)
        service.public_boundaries=proof
        try:
            service.start()
            yield service
        finally:
            service.stop()
