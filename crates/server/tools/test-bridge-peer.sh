#!/usr/bin/env bash
# Synthetic, offline, two-cluster test. The executable only receives --dry-run.
set -euo pipefail
if [[ $# != 2 || $(id -u) != 0 || $(readlink /proc/self/ns/mnt) == $(readlink /proc/1/ns/mnt) || $(readlink /proc/self/ns/net) == $(readlink /proc/1/ns/net) ]]; then
  echo 'Requires private network and mount namespaces, PG14 txz and a trusted bridge executable.' >&2
  exit 2
fi
archive=$(realpath "$1")
bridge=$(realpath "$2")
schema=$(realpath "$(dirname "$0")/../../market/schema.sql")
mount --make-rprivate /
mount -t tmpfs -o size=384m,mode=755 tmpfs /run
cd /run
install -m 0755 "$bridge" bridge
mkdir pg
tar -xJf "$archive" -C pg --no-same-owner
install -d -m 0700 -o nobody source stage postgresql jkc-close-stage
run=(setpriv --reuid=nobody --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin HOME=/nonexistent)
pg=("${run[@]}" LD_LIBRARY_PATH=/run/pg/lib)
"${pg[@]}" pg/bin/postgres --version | grep ' 14\.'
for dir in source stage; do
  "${pg[@]}" pg/bin/initdb -D "$dir" --no-locale -E UTF8 -U fixture_owner -A peer --auth-host=reject --no-sync >/dev/null
done
sql() {
  "${pg[@]}" pg/bin/postgres --single -D "$1" "$2" >/dev/null 2>fixture-errors
  if grep -Eq 'ERROR:|FATAL:' fixture-errors; then echo "Fixture failed: $1 $2" >&2; exit 1; fi
}
printf '%s\n' 'CREATE ROLE jkc_close_reader LOGIN NOINHERIT;' 'CREATE DATABASE synthetic_source;' | sql source postgres
printf '%s\n' 'CREATE ROLE jkc_close_stage LOGIN NOINHERIT;' 'CREATE DATABASE jkc_market_stage;' | sql stage postgres
echo 'REVOKE CREATE ON SCHEMA public FROM PUBLIC; CREATE SCHEMA jkc_close_stage AUTHORIZATION jkc_close_stage;' | sql stage jkc_market_stage
{
  sed 's/--.*//' "$schema" | tr '\n' ' '
  echo
  cat <<'SQL'
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
INSERT INTO fund_info(code,name,market,fund_type) SELECT lpad(i::text,6,'0'),'fixture','SH','index' FROM generate_series(1,2200) i;
INSERT INTO fund_category SELECT code,CASE WHEN code<='000500' THEN 'LOF' ELSE 'ETF' END FROM fund_info;
INSERT INTO fund_category VALUES ('000001','ETF'),('999999','LOF');
INSERT INTO fund_fee(code,purchase_fee_rate,purchase_status) SELECT code,0.0012,CASE WHEN code='000005' THEN 'suspended' END FROM fund_info WHERE code<>'000002';
INSERT INTO fund_daily(code,trade_date,close,nav,nav_date,suspension_status) SELECT code,current_date-i,1.1256,CASE WHEN code<>'000004' THEN 1 END,current_date-i,CASE WHEN code='000003' THEN 'suspended' END FROM fund_info CROSS JOIN generate_series(0,8) i WHERE code<>'000001' OR i=8;
UPDATE fund_fee SET purchase_fee_rate=NULL WHERE code='000006';
DELETE FROM fund_daily WHERE code='000007';
UPDATE fund_daily SET close=NULL WHERE code='000008';
REFRESH MATERIALIZED VIEW fund_snapshot;
GRANT SELECT(code,category) ON fund_category TO jkc_close_reader;
GRANT SELECT(code,name,fund_type,index_code,market,aum,listing_date,redeem_days,qdii_quota_status) ON fund_info TO jkc_close_reader;
GRANT SELECT(code,purchase_fee_rate,redemption_fee_rate,purchase_limit,purchase_status,redeem_status,fetched_at) ON fund_fee TO jkc_close_reader;
GRANT SELECT(code,name,fund_type,market,trade_date,close,nav,premium_rate,turnover_rate,change_pct,amount,volume,float_share,suspension_status,is_suspended,aum,purchase_status) ON fund_snapshot TO jkc_close_reader;
GRANT SELECT(code,trade_date,open,high,low,close,volume,amount,nav,nav_date,suspension_status,nav_type,float_share,total_share,premium_rate,turnover_rate,change_pct) ON fund_daily TO jkc_close_reader;
SQL
} | sql source synthetic_source
printf 'local synthetic_source jkc_close_reader peer map=fixture\nlocal all all reject\n' >source/pg_hba.conf
printf 'local jkc_market_stage jkc_close_stage peer map=fixture\nlocal all all reject\n' >stage/pg_hba.conf
echo 'fixture nobody jkc_close_reader' >source/pg_ident.conf
echo 'fixture nobody jkc_close_stage' >stage/pg_ident.conf
ctl() { local dir=$1; shift; "${pg[@]}" pg/bin/pg_ctl -D "$dir" -w "$@" >/dev/null; }
cleanup() {
  for dir in source stage; do if [[ -f $dir/postmaster.pid ]]; then ctl "$dir" -m fast stop; fi; done
}
trap cleanup EXIT
ctl source -l source/local.log -o "-h '' -k /run/postgresql -p 55440 -c shared_buffers=16MB -c max_connections=8" start
ctl stage -l stage/local.log -o "-h '' -k /run/jkc-close-stage -p 55441 -c shared_buffers=16MB -c max_connections=8" start
timeout 50 "${run[@]}" ./bridge --dry-run /run/postgresql 55440 synthetic_source 7 >summary
grep -Fx 'dry run rolled back' summary
grep -Fx 'fund_daily 15387' summary
cleanup
echo "DO \$\$ BEGIN IF EXISTS (SELECT FROM pg_class WHERE relnamespace='jkc_close_stage'::regnamespace) THEN RAISE EXCEPTION 'unexpected commit'; END IF; END \$\$;" | sql stage jkc_market_stage
echo 'PG14 peer dry-run passed, isolated stage empty'
