"""Private network namespace and disposable PG14 only. Synthetic dates."""
import json
import os
from pathlib import Path
import socket
import sys

if (not __debug__ or os.geteuid() != 0 or
        os.readlink('/proc/self/ns/net') == os.readlink('/proc/1/ns/net') or
        {name for _, name in socket.if_nameindex()} != {'lo'} or
        any(line.strip() for line in Path('/proc/net/route').read_text().splitlines()[1:])):
    raise SystemExit("Run only as an isolated test under unshare --net")

module = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(module.parent / 'tests'))
from isolation import Sandbox  # noqa: E402

binary = Path(sys.argv[1]).resolve(strict=True)
assert binary.name == "jkc_calendar_pg"

with Sandbox() as db:
    db.sql("""
       REVOKE CREATE ON SCHEMA public FROM PUBLIC;
       REVOKE TEMPORARY ON DATABASE postgres FROM PUBLIC;
       CREATE ROLE qa_calendar LOGIN NOSUPERUSER NOINHERIT NOCREATEDB NOCREATEROLE NOBYPASSRLS;
       CREATE TABLE trade_calendar(trade_date date PRIMARY KEY,is_trading boolean NOT NULL);
       CREATE TABLE archive_daily(trade_date date PRIMARY KEY);
       CREATE TABLE jkc_archive_revision(trade_date date,revision int,PRIMARY KEY(trade_date,revision));
    """)
    for _ in range(2):
        db.sql((module / 'schema.sql').read_text())
        db.sql("\\set calendar qa_calendar\n" + (module / 'grants.sql').read_text())

    def run(command='apply'):
        result = db.run([binary, 'synthetic', db.home, command],
                        env={**db.env, 'PGPASSFILE': str(db.home / 'absent')})
        return json.loads(result.stdout)

    def counts():
        return db.sql("SELECT (SELECT count(*) FROM trade_calendar),"
                      "(SELECT count(*) FROM jkc_calendar_release)")

    assert counts() == '0|0'
    first = run("preview")
    assert first['missing'] == 366 and first['conflicts'] == 0 and not first['ready']
    assert counts() == '0|0'
    db.sql("""INSERT INTO archive_daily VALUES ('2028-02-10');
               INSERT INTO jkc_archive_revision VALUES ('2028-02-12',1)""")
    assert run("preview")['missing_protected'] == 2
    assert run() == {'refused': 'calendar_protected'} and counts() == '0|0'
    db.sql("TRUNCATE archive_daily,jkc_archive_revision;"
           "INSERT INTO trade_calendar VALUES ('2028-02-10',true)")
    assert run("preview")['conflicts'] == 1
    assert run() == {'refused': 'calendar_conflict'} and counts() == '1|0'
    db.sql("UPDATE trade_calendar SET is_trading=false")
    db.sql("CREATE ROLE extra_test_role; GRANT extra_test_role TO qa_calendar")
    assert run() == {'refused': 'calendar_role'}
    db.sql("REVOKE extra_test_role FROM qa_calendar; GRANT UPDATE(is_trading) ON trade_calendar TO qa_calendar")
    assert run() == {'refused': 'calendar_role'} and counts() == '1|0'
    db.sql("REVOKE UPDATE(is_trading) ON trade_calendar FROM qa_calendar")
    db.sql("""CREATE FUNCTION inject_loss() RETURNS trigger LANGUAGE plpgsql AS $body$
        BEGIN IF NEW.trade_date='2028-02-29' THEN RETURN NULL; END IF;
        RETURN NEW; END $body$;
        CREATE TRIGGER synthetic_missing_day BEFORE INSERT ON trade_calendar FOR EACH ROW
        EXECUTE FUNCTION inject_loss()""")
    assert run() == {'refused': 'calendar_readback'} and counts() == '1|0'
    db.sql("DROP TRIGGER synthetic_missing_day ON trade_calendar")
    applied = run()
    assert applied["inserted"] == 365 and applied["registered"] == 1 and counts() == '366|1'
    repeated = run()
    assert repeated["inserted"] == 0 and repeated["registered"] == 0 and repeated['ready']
    assert repeated['matched'] == 366 and counts() == '366|1'
    assert db.sql("SELECT count(*) FROM trade_calendar WHERE "
                  "is_trading AND extract(isodow FROM trade_date)>5") == '0'
print("PASS isolated calendar PG14, protected legacy and revision dates, access, rollback, 366 days and idempotence")
