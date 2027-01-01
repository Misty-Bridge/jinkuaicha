#!/usr/bin/env bash
# Synthetic PG14 only. Rehearses migration, preflight and rollback, never --run.
set -euo pipefail
ulimit -c 0
umask 077
[[ $# == 2 && $2 =~ ^[a-f0-9]{64}$ ]]
bundle=$(realpath -- "$1")
[[ $(sha256sum "$bundle/SHA256SUMS" | cut -d' ' -f1) == "$2" ]]
(
    cd "$bundle"
    for f in jkc_worker sql/{ingest-schema,worker,worker-market-grants,archive-schema}.sql; do
        [[ -f "$f" && ! -L "$f" && $(awk -v f="$f" '$2==f {count++} END {print count+0}' SHA256SUMS) == 1 ]]
    done
    [[ $(wc -l < SHA256SUMS) == 5 ]]
    sha256sum -c --strict SHA256SUMS >/dev/null
)
cd "$(dirname "$0")/../.."
source deploy/tests/private-pg.sh
unset JKC_DATABASE_URL JKC_INGEST_ARCHIVE_ENABLED JKC_INGEST_ENABLED JKC_SLOW_SUMMARY
export PGAPPNAME=jkc_synthetic_shift
[[ "$PGHOST" == /tmp/jkc01-pg.* && "$PGUSER" == jkc_synthetic && "$PGPORT" == 25431 ]]
install -m 0555 "$bundle/jkc_worker" "$PGHOST/worker"
src=deploy/market
role=jkc_market_worker
sql="$bundle/sql"
install_sql(){
    psql01 -f "$sql/ingest-schema.sql" -f "$sql/worker.sql" >/dev/null
}
denied() { if "$@" >/dev/null 2>&1; then echo 'gate incorrectly accepted' >&2;exit 1;fi; }
audit(){ psql01 -f "$src/precheck.sql"; }
cli(){
    "${owner[@]}" env PGUSER="$role" PGHOST="$PGHOST" PGPORT="$PGPORT" PGDATABASE=postgres \
        PGCONNECT_TIMEOUT=2 PGAPPNAME=jkc_market_worker \
        timeout 8 "$PGHOST/worker" "$1" 2026-12-25
}
inspect(){
    cli --preflight | python3 -IB -c '
import sys,json
x=json.load(sys.stdin)
assert x["mode"]==sys.argv[1],(x["mode"],x.get("previous_archive_issue"))
assert x["read_only"] and not x["archive_enabled"] and not x["schema_create"]
assert x["can_start"]==(sys.argv[1]=="ready")
print("checked_preflight="+x["mode"])
' "$1"
}
digest(){
  psql01 <<'SQL' | sha256sum | cut -d' ' -f1
SELECT to_jsonb(r) FROM public.fund_daily r ORDER BY code,trade_date;
SELECT to_jsonb(r) FROM public.archive_daily r ORDER BY trade_date;
SELECT to_jsonb(r) FROM public.archive_activation r;
SELECT to_jsonb(r) FROM public.jkc_archive_revision r ORDER BY trade_date,revision;
SELECT to_jsonb(r) FROM public.jkc_archive_authority r;
SELECT to_jsonb(r) FROM public.jkc_archive_excerpt_release r ORDER BY release_id;
SQL
}
# The old archive, activation and grants must remain untouched.
psql01 -f storage/schema.sql -f "$sql/archive-schema.sql"
psql01 <<'SQL'
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
INSERT INTO archive_activation(singleton,activated_at) VALUES(true,'2026-12-23 11:00+08');
SQL
python3 -IB - <<'PYFIX' |psql01 >/dev/null
import json,hashlib
def digest(b):return hashlib.sha256(b).hexdigest()
def canonical(o):return json.dumps(o,sort_keys=True,separators=(',',':')).encode()
def ident(o):return digest(canonical(o))
sample_count=20
def seed(day,rev=True):
    codes=[f'{160000+i:06d}' for i in range(1,sample_count+1)]
    original=dict(trade_date=day,expected=sample_count,saved=sample_count-1,price_saved=sample_count-1,partial=True,coverage_ok=True,
       universe=sample_count,excluded={},codes=codes[:-1],zero_codes=[],missing_codes=codes[-1:],pending_info_codes=[])
    evidence=ident([day,'synthetic',codes])
    link=dict(state='manual',missing_codes=codes[-1:],pending_info_codes=[],expected=sample_count,saved=sample_count-1,receipt_hash=ident(original))
    rec=dict(trade_date=day,revision=1,batch_id='qa-'+day,state='complete',verified=True,expected=sample_count,saved=sample_count,
         expected_codes=codes,price_saved=sample_count-1,codes=codes,zero_codes=codes[-1:],zero_evidence={codes[-1]:{'synthetic':True}},missing_codes=[],universe=sample_count,excluded={},
         legacy=link,fingerprint=evidence,pure_nav_trading=[],pending_info=[],reasons={},reviewed_excerpt={},reason='')
    q=f"""INSERT INTO archive_daily(trade_date,due_at,state,run_id,dispatches,attempts,updated_at,expected,saved,receipt)
          VALUES('{day}',date '{day}'+interval '32 hours 30 minutes','manual','qa-{day}',3,3,date '{day}'+interval '32 hours 51 minutes',{sample_count},{sample_count-1},'{canonical(original).decode()}'::jsonb);"""
    if rev:q+=f"""
       INSERT INTO jkc_archive_revision(trade_date,revision,batch_id,request_hash,evidence_hash,state,expected,price_saved,saved,receipt,recorded_at)
       VALUES('{day}',1,'qa-{day}','{ident([day,"request"])}','{evidence}','complete',{sample_count},{sample_count-1},{sample_count},'{canonical(rec).decode()}'::jsonb,date '{day}'+interval '32 hours 55 minutes');"""
    return q
print("SET TIME ZONE 'Asia/Shanghai';")
for d in ['2026-12-23','2026-12-24']:print(seed(d))
PYFIX
psql01 <<'SQL'
INSERT INTO fund_info(code,name,market) VALUES ('100001','合成样本','SZ'),('500001','合成样本','SH');
INSERT INTO fund_category VALUES('100001','LOF'),('500001','ETF');
INSERT INTO fund_daily(code,trade_date,open,high,low,close,volume,amount,nav,nav_type,nav_date,data_source)
    VALUES ('100001','2026-12-24',1,1,1,1,1100,1100,1,'confirmed','2026-12-24','tencent_kline'),
           ('500001','2026-12-24',1,1,1,1,100,NULL,1,'confirmed','2026-12-24','tencent_kline');
SQL
before=$(digest)
denied psql01 -f "$src/role.sql"
# A fresh transactional rehearsal strips only the package's outer BEGIN / COMMIT.
# No replay of a production table or exception-authority bootstrap.
{
    echo 'BEGIN;'
    for f in "$sql/ingest-schema.sql" "$sql/worker.sql"; do
        [[ $(grep -c '^BEGIN;$' "$f") == 1 && $(grep -c '^COMMIT;$' "$f") == 1 ]]
        sed '/^BEGIN;$/d;/^COMMIT;$/d' "$f"
    done
    echo 'ROLLBACK;'
} | psql01
[[ $(psql01 -c "SELECT count(*) FROM pg_class WHERE relnamespace='public'::regnamespace AND left(relname,11)='jkc_ingest_'") == 0 ]]
[[ $(digest) == "$before" ]]
install_sql
psql01 -f "$src/role.sql" >/dev/null
denied psql01 -f "$src/role.sql"
denied audit
psql01 -v worker="$role" -f "$sql/worker-market-grants.sql" >/dev/null
audit
if grep -q 'CREATE TABLE IF NOT EXISTS public.jkc_ingest_cutover' "$sql/worker.sql"; then
    audit_cutover() { psql01 -f "$src/precheck-cutover.sql" >/dev/null; }
    audit_cutover
    for perm in 'UPDATE(checked_at)' 'DELETE' 'TRUNCATE'; do
        psql01 -c "GRANT $perm ON public.jkc_ingest_cutover TO $role"
        denied audit_cutover
        psql01 -c "REVOKE $perm ON public.jkc_ingest_cutover FROM $role"
    done
    psql01 -c "GRANT SELECT ON public.jkc_ingest_cutover TO PUBLIC"
    denied audit_cutover
    psql01 -c "REVOKE SELECT ON public.jkc_ingest_cutover FROM PUBLIC"
    audit_cutover
    echo 'cutover=append-only, denied public or column drift'
else
    denied psql01 -f "$src/precheck-cutover.sql"
fi
psql01 -c "ALTER ROLE $role LOGIN"
inspect read_only_connection
psql01 -c "ALTER ROLE $role SET default_transaction_read_only=off"
inspect calendar_missing
psql01 -c "INSERT INTO trade_calendar VALUES('2026-12-25',true)"
inspect calendar_scope
psql01 -c "DELETE FROM trade_calendar WHERE trade_date='2026-12-25'"
psql01 -f calendar/schema.sql >/dev/null
python3 -IB deploy/market/test-calendar.py |psql01 >/dev/null
psql01 -c "GRANT SELECT(trade_year,version,manifest,sse_body,szse_body) ON jkc_calendar_release TO $role" >/dev/null
psql01 -c "GRANT SELECT(singleton,activated_at) ON archive_activation TO $role;GRANT SELECT(due_at) ON archive_daily TO $role;"
psql01 -c "INSERT INTO trade_calendar SELECT k::date,v::boolean FROM jkc_calendar_release,LATERAL jsonb_each_text(manifest->'days') dst(k,v);"
inspect ready
cli --plan | python3 -IB -c '
import sys,json
x=json.load(sys.stdin)
assert x["day"]=="2026-12-25" and x["calendar"]["partition_ok"] and x["calendar"]["next_year_ok"]
assert len(x["planned"])>0
print("calendar=complete partition=covered")
'
for at in 08:55:00 09:00:01 09:11:00; do
  cli --plan | python3 -IB deploy/market/review-plan.py "2026-12-25T$at+08:00" | python3 -IB -c '
import sys,json
x=json.load(sys.stdin)
slots=[j["kind"] for j in x["already_due_but_unexpired"]]
expected={"08:55:00":["nav","maintenance"],"09:00:01":["nav","maintenance","info"],
          "09:11:00":["nav","maintenance","info","roster"]}
assert slots==expected[sys.argv[1]] and x["archive_disabled"]
assert x["theoretical_archive_due"]==["2026-12-26T08:30:00+08:00"]
print("retained_review="+",".join(slots))
' "$at"
done
if cli --plan | python3 -IB deploy/market/review-plan.py "2026-12-26T08:00:00+08:00" >/dev/null 2>&1; then exit 9;fi
psql01 -c "UPDATE archive_daily SET state='queued' WHERE trade_date='2026-12-24'"
inspect legacy_busy
psql01 -c "UPDATE archive_daily SET state='manual' WHERE trade_date='2026-12-24'"
remove_prior(){
 psql01 -c "REVOKE SELECT(singleton,activated_at) ON archive_activation FROM $role;REVOKE SELECT(due_at) ON archive_daily FROM $role;REVOKE SELECT(trade_year,version,manifest,sse_body,szse_body) ON jkc_calendar_release FROM $role;"
}
restore_prior(){
 psql01 -c "GRANT SELECT(trade_year,version,manifest,sse_body,szse_body) ON jkc_calendar_release TO $role" >/dev/null
 psql01 -c "GRANT SELECT(singleton,activated_at) ON archive_activation TO $role;GRANT SELECT(due_at) ON archive_daily TO $role;"
}
for perm in 'INSERT'  'INSERT(batch_id)'; do
    psql01 -c "GRANT $perm ON jkc_archive_revision TO $role"
    inspect writer_scope
    psql01 -c "ALTER ROLE $role SET default_transaction_read_only=on"
    remove_prior
    denied audit
    psql01 -c "REVOKE $perm ON jkc_archive_revision FROM $role"
    audit >/dev/null
    restore_prior
    psql01 -c "ALTER ROLE $role SET default_transaction_read_only=off"
done
inspect ready
psql01 -c "ALTER ROLE $role SET default_transaction_read_only=on"
remove_prior
audit
for perm in 'SELECT ON user_alert' 'UPDATE(code) ON fund_info' 'UPDATE ON jkc_ingest_original' 'INSERT ON archive_activation'; do
    psql01 -c "GRANT $perm TO $role"
    denied audit
    psql01 -c "REVOKE $perm FROM $role"
done
psql01 -c "GRANT SELECT ON fetch_progress TO $role"
denied psql01 -f "$src/withdraw.sql"
[[ $(psql01 -c "SELECT rolcanlogin FROM pg_roles WHERE rolname='$role'") == f ]]
psql01 -c "REVOKE SELECT ON fetch_progress FROM $role"
psql01 -f "$src/withdraw.sql" >/dev/null
[[ $(psql01 -c "SELECT count(*) FROM pg_roles WHERE rolname='$role'") == 0 ]]
[[ $(psql01 -c "SELECT count(*) FROM jkc_ingest_job") == 0 ]]
[[ $(digest) == "$before" ]]
echo 'PASS pre-worker DDL rollback, scoped ACL, archive guards, day/partition, NOLOGIN + withdrawal, unchanged legacy data'
