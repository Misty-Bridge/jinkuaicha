#!/usr/bin/env bash
# Only synthetic rows and a temporary PG14 server over a private Unix socket.
set -euo pipefail
umask 077
cd "$(dirname "$0")/../.."
source deploy/tests/private-pg.sh
image=(bash deploy/market/image.sh)
private="$PGHOST/backup"
mkdir -m700 "$private"
fail() { echo 'unexpected success' >&2; exit 1; }
deny() {
    local message
    if message=$("$@" 2>&1); then fail; fi
    [[ "$message" == 'market_image_error stage='* ]]
}
psql01 -f storage/schema.sql
psql01 <<'SQL'
CREATE TABLE asset_daily_2024 PARTITION OF asset_daily FOR VALUES FROM ('2024-01-01') TO ('2025-01-01');
INSERT INTO fund_info(code,name,market) VALUES('100001','合成,带分隔','SH');
INSERT INTO fund_fee(code,purchase_fee_rate) VALUES('100001',0.1234);
INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav) VALUES
 ('100001','2024-01-02',1.1199,11,NULL,1.1300),('100002','2024-01-02',NULL,0,0,NULL);
INSERT INTO fund_holdings(code,holdings) VALUES ('100001','[{"asset":"SYNTH"}]');
INSERT INTO fund_category VALUES('100001','LOF');
INSERT INTO asset_master(code,name) VALUES('SYNTH','离线合成');
INSERT INTO asset_daily(code,trade_date,close) VALUES('SYNTH','2024-01-02',2.3456),('SYNTH','2025-01-02',2.3450);
INSERT INTO fund_asset_map(fund_code,asset_code,report_date,weight) VALUES('100001','SYNTH','2024-01-02',0.1199);
INSERT INTO fund_est_nav(code,trade_date,snapshot_time,est_nav) VALUES
 ('100001','2024-01-02','2024-01-02 15:00:45+08',0.9998);
INSERT INTO trade_calendar VALUES('2024-01-02',true);
INSERT INTO job_log(job_name,status,detail) VALUES('fixture','ok','EXCLUDED_FIXTURE');
INSERT INTO admin_audit_log(user_id,action,detail) VALUES('fixture','none','EXCLUDED_FIXTURE');
SQL
digest() {
    local t
    for t in fund_info fund_daily fund_fee fund_category fund_holdings asset_daily asset_master fund_asset_map fund_est_nav trade_calendar; do
        psql01 -c "SELECT to_jsonb(t)::text FROM public.$t t ORDER BY 1"
    done | sha256sum | cut -d' ' -f1
}
before=$(digest)
backup=$private/base
pin=$("${image[@]}" --backup "$backup" pre-worker)
pin=${pin##*=}
[[ $pin =~ ^[a-f0-9]{64}$ ]]
[[ "$(digest)" == "$before" ]]
[[ $(find "$backup" -maxdepth 1 -name '*.pg14.gz' | wc -l) == 10 ]]
if gzip -dc "$backup"/*.pg14.gz | grep -a 'EXCLUDED_FIXTURE' >/dev/null; then fail; fi
deny "${image[@]}" --backup "$backup" pre-worker
deny "${image[@]}" --restore-isolated "$backup" "$pin"
psql01 -c "ALTER TABLE fund_info ADD COLUMN extra text; CREATE TABLE jkc_ingest_job(id int)"
deny "${image[@]}" --backup "$private/worker_present" pre-worker
psql01 -c 'DROP TABLE jkc_ingest_job'
deny "${image[@]}" --backup "$private/extra_column" pre-worker
psql01 -c 'ALTER TABLE fund_info DROP COLUMN extra'
psql01 -c 'CREATE DATABASE jkc_market_restore'
export PGDATABASE=jkc_market_restore
psql01 -f storage/schema.sql
deny "${image[@]}" --restore-isolated "$backup" "$(printf '0%.0s' {1..64})"
cp "$backup/fund_daily.pg14.gz" "$private/copy.gz"
printf 'trailing' >> "$backup/fund_daily.pg14.gz"
deny "${image[@]}" --restore-isolated "$backup" "$pin"
mv "$private/copy.gz" "$backup/fund_daily.pg14.gz"
psql01 -c 'ALTER TABLE trade_calendar ADD CONSTRAINT test_reject CHECK (NOT is_trading)'
deny "${image[@]}" --restore-isolated "$backup" "$pin"
[[ "$(psql01 -c 'SELECT count(*) FROM fund_daily')" == 0 ]]
psql01 -c 'ALTER TABLE trade_calendar DROP CONSTRAINT test_reject'
"${image[@]}" --restore-isolated "$backup" "$pin"
[[ "$(digest)" == "$before" ]]
[[ "$(psql01 -c 'SELECT (SELECT count(*) FROM job_log)+(SELECT count(*) FROM admin_audit_log)')" == 0 ]]
deny "${image[@]}" --restore-isolated "$backup" "$pin"
[[ "$(digest)" == "$before" ]]
echo 'PASS PG14 10 public relations incl. partition + default, exact digest, excluded logs, 8 refusal paths and atomic rollback'
