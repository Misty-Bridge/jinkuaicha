#!/usr/bin/env bash
# Only run this file with the trusted local PG14 archive and the Linux release binary.
set -euo pipefail
if [[ "$EUID" != 0 ]]; then echo 'requires private mount namespace privileges'; exit 1; fi
cd "$(dirname "$(readlink -f "$0")")"
# Never mount anything in the caller's namespace.
exec unshare --mount --net --propagation private -- bash -seu <<'PRIVATE'
set -euo pipefail
pkg=$JKC_PKG
bin=$JKC_BIN
test -f "$bin"
test -f ../market/schema.sql
mount -t tmpfs -o size=256m,mode=755 tmpfs /run
mkdir /run/pg /run/jkc-identity /run/data /run/inbox
printf '%s\n' 'root:x:0:0:root:/root:/bin/sh' 'unit_pg:x:31001:31001:test:/run:/bin/false' 'jkc_ingest:x:31002:31001:test:/run:/bin/false' >/run/localusers
mount --bind /run/localusers /etc/passwd
chown 31001:31001 /run/jkc-identity /run/data
chmod 750 /run/jkc-identity
chmod 700 /run/data
tar xzf "$pkg" -C /run/pg --strip-components=2
cp "$bin" /run/jkc-ingest
chmod 755 /run/jkc-ingest /run/pg/bin/*
export LD_LIBRARY_PATH=/run/pg/lib
ldconfig -n /run/pg/lib
ldd /run/pg/bin/postgres | grep 'not found' || true
mkdir /run/setup
cp ../market/schema.sql /run/setup/core.sql
cp schema.sql peer.sql replay.sql /run/setup/
cd /run
pg(){ setpriv --reuid 31001 --regid 31001 --clear-groups "$@"; }
pg /run/pg/bin/initdb -D /run/data --no-sync --locale=C -E UTF8 --auth-local=peer --auth-host=reject >/dev/null
cat >>/run/data/postgresql.conf <<'EOF'
listen_addresses=''
unix_socket_directories='/run/jkc-identity'
port=55439
unix_socket_permissions=0770
shared_buffers='16MB'
max_connections=10
fsync=on
EOF
pg /run/pg/bin/pg_ctl -D /run/data -l /run/data/pg.log -w start
trap 'pg /run/pg/bin/pg_ctl -D /run/data -m fast -w stop' EXIT
cat >/run/setup/db.py <<'PY'
import ctypes as c, datetime as dt, json, pathlib
pq=c.CDLL('/run/pg/lib/libpq.so.5.14')
ptr=c.c_void_p
s=c.c_char_p
for fn,args,t in [('PQconnectdb',[s],ptr),('PQstatus',[ptr],c.c_int),('PQexec',[ptr,s],ptr),('PQresultStatus',[ptr],c.c_int),('PQgetvalue',[ptr,c.c_int,c.c_int],s),('PQclear',[ptr],None),('PQfinish',[ptr],None)]:
 f=getattr(pq,fn);f.argtypes=args;f.restype=t
def conn(db):
 h=pq.PQconnectdb(('host=/run/jkc-identity port=55439 dbname='+db+' user=unit_pg').encode())
 assert pq.PQstatus(h)==0
 return h
def sql(q):
 r=pq.PQexec(h,q.encode())
 if pq.PQresultStatus(r) not in (1,2):raise RuntimeError('synthetic SQL rejected')
 val=pq.PQgetvalue(r,0,0).decode() if pq.PQresultStatus(r)==2 else None
 pq.PQclear(r)
 return val
PY
export PYTHONPATH=/run/setup
pg python3 - <<'PY'
exec(open('/run/setup/db.py').read())
h=conn('postgres')
print('pg_version',sql("SHOW server_version"))
sql("CREATE ROLE jkc_ddl NOLOGIN; CREATE ROLE jkc_ingest LOGIN NOINHERIT CONNECTION LIMIT 1")
sql("CREATE DATABASE jkc_market_replay OWNER jkc_ddl")
pq.PQfinish(h)
h=conn("jkc_market_replay")
sql("REVOKE ALL ON DATABASE jkc_market_replay FROM PUBLIC; GRANT CONNECT ON DATABASE jkc_market_replay TO jkc_ingest; REVOKE CREATE ON SCHEMA public FROM PUBLIC; GRANT ALL ON SCHEMA public TO jkc_ddl; SET ROLE jkc_ddl")
for f in ('core.sql','schema.sql','peer.sql','replay.sql'):sql(pathlib.Path('/run/setup',f).read_text())
sql("""INSERT INTO trade_calendar VALUES ('2026-06-11',true),('2026-06-12',true);
INSERT INTO fund_info(code,name,market)
SELECT n::text,'sample','SH' FROM generate_series(510000,511686) n
UNION ALL SELECT n::text,'sample','SH' FROM generate_series(501000,501411) n;
INSERT INTO fund_category SELECT code, CASE WHEN code LIKE '51%' THEN 'ETF' ELSE 'LOF' END FROM fund_info;
INSERT INTO fund_category SELECT n::text,'ETF' FROM generate_series(515000,515466) n
UNION ALL SELECT n::text,'LOF' FROM generate_series(505000,505062) n;
INSERT INTO fund_daily(code,trade_date,close,nav,nav_date,premium_rate,suspension_status)
SELECT code,'2026-06-11',1.05,CASE WHEN code>='501006' THEN 1 END,
    CASE WHEN code>='501006' THEN date '2026-06-11' END,
    CASE WHEN code>='501006' THEN 5 END,
    CASE WHEN code IN ('510000','510001','510002','501006','501007','501008') THEN 'suspended' ELSE 'trading' END FROM fund_info;
INSERT INTO fund_fee(code,purchase_status,fetched_at)
SELECT code,CASE WHEN code BETWEEN '510003' AND '510111' OR code BETWEEN '501009' AND '501062'
THEN 'suspended' ELSE 'open' END, '2026-06-11 10:00+08' FROM fund_info;
INSERT INTO fund_info(code,name,market) VALUES('515000','synthetic delisted','SH');
REFRESH MATERIALIZED VIEW fund_snapshot;
INSERT INTO jkc_publish.replay_roster(code,first_day,delisted_on,delisting_ref)
VALUES('515000','2026-06-11','2026-06-12','synthetic-exchange-notice');
INSERT INTO jkc_publish.replay_roster(code,first_day) SELECT code,'2026-06-11' FROM fund_snapshot WHERE close IS NOT NULL;
""")
assert sql("SELECT sum(evidenced_delistings) FROM jkc_publish.replay_coverage")=='1'
assert sql("SELECT sum(suspended) FROM jkc_publish.replay_coverage")=='6'
assert sql("SELECT sum(purchase_suspended) FROM jkc_publish.replay_coverage")=='163'
assert sql("SELECT sum(missing_nav) FROM jkc_publish.replay_coverage")=='6'
assert sql("SELECT sum(pending_close) FROM jkc_publish.replay_coverage")=='530'
assert sql("SELECT count(*) FROM fund_snapshot WHERE close IS NOT NULL AND NOT is_suspended AND premium_rate IS NOT NULL AND purchase_status='open'")=='1924'
print('synthetic baseline: 2099 selected, 530 pending, 1 explicit delisting, 1924 visible')
assert sql("SELECT NOT has_table_privilege('jkc_ingest','trade_calendar','UPDATE') AND NOT has_table_privilege('jkc_ingest','jkc_publish.replay_slots','INSERT') AND NOT has_table_privilege('jkc_ingest','fund_holdings','SELECT')")=='t'
# Verify locks retained by the actual owner function before COMMIT.
sql("BEGIN; SET LOCAL ROLE jkc_ingest; SELECT jkc_publish.refresh_snapshot()")
assert sql("SELECT count(*) FROM pg_locks WHERE pid=pg_backend_pid() AND relation='public.fund_snapshot'::regclass AND granted AND mode='ExclusiveLock'")=='1'
assert sql("SELECT count(*) FROM pg_locks WHERE pid=pg_backend_pid() AND relation='public.fund_snapshot'::regclass AND granted AND mode='AccessExclusiveLock'")=='0'
sql("ROLLBACK")
print('concurrent refresh lock verified')
codes=[str(i) for i in range(501000,501412)]+[str(i) for i in range(510000,511687)]
def qt(code):
 f=['']*39
 for i,v in [(1,'sample'),(2,code),(3,'1.10'),(4,'1.05'),(6,'100'),(30,'20260612100120'),(32,'4.76'),(37,'1.1')]:f[i]=v
 return 'v_sh'+code+'="'+'~'.join(f)+'";'
base=pathlib.Path('/run/data')
for n,(job,kind,stamp) in enumerate([('quote','qt','202606121000'),('bar','day','202606122030'),('nav','lsjz','202606122200'),('archive','daily_save','202606130830')]):
 slot=dt.datetime.strptime(stamp,'%Y%m%d%H%M')
 received=slot+dt.timedelta(minutes=2)
 asof=received+dt.timedelta(seconds=20)
 ref='public-'+stamp[:8]+f'-{n:03}'
 sql(f"INSERT INTO jkc_publish.replay_slots VALUES('{kind}','{slot}','{asof}','{ref}',2099)")
 plan=dict(enabled=True,job=job,slot=slot.isoformat(),expected_count=len(codes))
 if job!='archive':plan['inbox']='/run/inbox'
 params=dict(plan=plan,source_ref=ref,as_of=asof.isoformat())
 for keep in (False,True):
  params['keep']=keep
  (base/f'{job}{int(keep)}.json').write_text(json.dumps(params))
 if n==0:
  params['as_of']=(asof+dt.timedelta(seconds=1)).isoformat()
  (base/'wrong.json').write_text(json.dumps(params))
 if job=='archive':continue
 for i in range(0,len(codes),50):
  part=codes[i:i+50]
  frame=dict(at=received.isoformat()+'+08:00',quotes=[],nav={},bars=None)
  if job=='quote':frame['quotes']=[qt(c) for c in part]
  if job=='bar':frame['bars']=dict(code=0,data={'sh'+c:dict(day=[['2026-06-12','1.05','1.10','1.15','1.00','100']]) for c in part})
  if job=='nav':frame['nav']={c:dict(ErrCode=0,Data=dict(LSJZList=[dict(FSRQ='2026-06-12',DWJZ='1.00',SGZT='暂停' if c=='510003' else '开放',SHZT='开放')])) for c in part}
  name=base/f'{stamp}-{kind}-{i//50:04}.json'
  name.write_text(json.dumps(frame))
  if n==0 and i==0:
   for key,text in [('stale','20260612095000'),('changed','20260612100110')]:
    (base/(key+'.json')).write_text(json.dumps(frame).replace('20260612100120',text))
pq.PQfinish(h)
PY
cp /run/data/*.json /run/inbox/
chmod 644 /run/inbox/*
worker(){ setpriv --reuid 31002 --regid 31001 --clear-groups env -i PATH=/usr/bin:/bin JKC_INGEST_REPLAY=1 /run/jkc-ingest --peer-replay "/run/inbox/$1.json"; }
reject(){ if worker "$1"; then echo 'unexpected acceptance'; exit 1; fi; }
check(){
 pg python3 - "$1" <<'PY'
import sys
exec(open('/run/setup/db.py').read())
h=conn('jkc_market_replay')
n=int(sys.argv[1])
assert int(sql("SELECT count(*) FROM jkc_publish.replay_receipts"))==n
assert int(sql("SELECT count(*) FROM jkc_publish.rounds"))==n
assert int(sql("SELECT count(*) FROM ingest_point WHERE data ? 'replay_ref'"))==2099*min(n,3)
if n:
 assert sql("SELECT count(*) FROM ingest_point WHERE kind='qt' AND observed='2026-06-12 10:01:20' AND (data->>'received_at')::timestamp='2026-06-12 10:02'")=='2099'
if n<4:
 assert sql("SELECT count(*) FROM fund_snapshot WHERE trade_date='2026-06-11'")=='2099'
else:
 assert sql("SELECT count(*) FROM fund_snapshot WHERE trade_date='2026-06-12' AND close=1.1 AND nav=1 AND premium_rate=10")=='2099'
 assert sql("SELECT count(*) FROM fund_snapshot WHERE purchase_status='suspended'")=='1'
 assert sql("SELECT count(*) FROM fund_daily WHERE trade_date='2026-06-12' AND data_source='public_day' AND nav_source='public_nav'")=='2099'
 assert sql("SELECT count(*) FROM fund_fee WHERE fetched_at='2026-06-12 22:02+08'")=='2099'
 assert sql("SELECT count(*) FROM fund_est_verified")=='0'
 assert sql("SELECT count(*) FROM jkc_publish.replay_coverage WHERE pending_close>0")=='2'
print('verified cycles',n)
pq.PQfinish(h)
PY
}
reject wrong
reject bar1
first=/run/inbox/202606121000-qt-0000.json
cp /run/inbox/stale.json "$first"
reject quote1
cp /run/data/202606121000-qt-0000.json "$first"
check 0
n=0
for job in quote bar nav archive; do
 # Break the concurrent-refresh prerequisite in the disposable fixture only.
 # A failed refresh must roll back the NAV writes and both receipts.
 if [[ "$job" == nav ]]; then
   pg python3 - <<'PY'
exec(open('/run/setup/db.py').read())
h=conn('jkc_market_replay')
sql("SET ROLE jkc_ddl; DROP INDEX public.idx_snapshot_code")
pq.PQfinish(h)
PY
   reject nav1
   check 2
   pg python3 - <<'PY'
exec(open('/run/setup/db.py').read())
h=conn('jkc_market_replay')
assert sql("SELECT count(*) FROM fund_daily WHERE trade_date='2026-06-12'")=='0'
assert sql("SELECT count(*) FROM fund_fee WHERE fetched_at='2026-06-12 22:02+08'")=='0'
sql("SET ROLE jkc_ddl; CREATE UNIQUE INDEX idx_snapshot_code ON public.fund_snapshot(code)")
print('missing-index rollback verified')
pq.PQfinish(h)
PY
 fi
 if [[ "$job" == archive ]]; then
   reject archive1
   check 3
   pg python3 - <<'PY'
exec(open('/run/setup/db.py').read())
h=conn('jkc_market_replay')
sql("SET ROLE jkc_ddl; INSERT INTO trade_calendar VALUES ('2026-06-13',false)")
pq.PQfinish(h)
PY
 fi
 worker "${job}0"
 check "$n"
 worker "${job}1"
 worker "${job}1"
 n=$((n+1))
 check "$n"
 if [[ "$job" == quote ]]; then
   cp /run/inbox/changed.json "$first"
   reject quote1
   check 1
 fi
done
PRIVATE
