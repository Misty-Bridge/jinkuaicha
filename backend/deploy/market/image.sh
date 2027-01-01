#!/usr/bin/env bash
# One PG14 transaction. Covers the legacy public-market write set of a market-only worker.
# The restore path only accepts an empty, disposable PG14 cluster with TCP disabled.
set -euo pipefail
umask 077
export LC_ALL=C
die() { printf 'market_image_error stage=%s\n' "$1" >&2; exit 1; }
[[ $# == 3 ]] || die arguments
mode=$1 image=$2 pin=$3
[[ $mode == --backup || $mode == --restore-isolated ]] || die mode
[[ "$image" =~ ^/[A-Za-z0-9_./-]+/[A-Za-z0-9_-]+$ && $(realpath -m -- "$image") == "$image" ]] || die location
parent=$(dirname -- "$image")
[[ $(stat -c %u:%a "$parent") == "$(id -u):700" ]] || die private_parent
[[ ${PGHOST:-} == /* && ${PGPORT:-} =~ ^[0-9]{1,5}$ && ${PGDATABASE:-} =~ ^[a-zA-Z0-9_-]+$ ]] || die local_database
[[ -S "$PGHOST/.s.PGSQL.$PGPORT" ]] || die local_socket
unset PGHOSTADDR PGPASSWORD PGSERVICE PGSERVICEFILE PGREQUIREPEER
export PGOPTIONS='-c statement_timeout=120s -c lock_timeout=250ms -c idle_in_transaction_session_timeout=8s -c max_parallel_workers_per_gather=0 -c search_path=pg_catalog,public -c jit=off'
export PGPASSFILE=/dev/null PGCONNECT_TIMEOUT=3 PGAPPNAME=jkc_market_image PGCLIENTENCODING=UTF8
[[ $(psql --version) == *" 14."* ]] || die client_version
psql_m() { psql -XwqAt -v ON_ERROR_STOP=1 "$@" 2>/dev/null; }
# Each listed relation must have exactly these columns. Do not add wildcards,
# identity tables, job payloads, system tables, provider originals or admin logs.
fields=(
 'fund_info code,name,short_name,fund_type,index_code,market,aum,listing_date,redeem_days,qdii_quota_status,updated_at'
 'fund_daily code,trade_date,open,high,low,close,volume,amount,nav,nav_date,nav_type,nav_source,data_source,float_share,total_share,premium_rate,turnover_rate,change_pct,suspension_status,fetch_batch_id,created_at,updated_at'
 'fund_category code,category'
 'fund_fee code,purchase_fee_rate,redemption_fee_rate,purchase_limit,purchase_status,redeem_status,fetched_at'
 'fund_holdings code,quarter,report_date,holdings,updated_at'
 'asset_master code,name,asset_type,market,updated_at'
 'asset_daily code,trade_date,close,change_pct,volume,amount,created_at'
 'fund_asset_map fund_code,asset_code,report_date,weight,created_at'
 'fund_est_nav code,trade_date,est_nav,est_change_pct,holdings_contrib,index_contrib,coverage,nav,created_at,snapshot_time'
 'trade_calendar trade_date,is_trading'
)
files=(shape.sha256)
guard=
copies=
names=
for entry in "${fields[@]}"; do
  read -r rel cols <<<"$entry"
  file=$rel.pg14.gz
  files+=("$file")
  names+=",'$rel'"
  guard+="
    IF NOT EXISTS (
      SELECT 1 FROM pg_class c
      WHERE c.oid='public.$rel'::regclass AND c.relkind IN ('r','p') AND NOT c.relrowsecurity
        AND c.relpersistence='p' AND (c.relkind='p' OR NOT c.relhassubclass)
        AND NOT EXISTS (SELECT FROM pg_partition_tree(c.oid) pt JOIN pg_class child ON child.oid=pt.relid
          WHERE child.relnamespace<>'public'::regnamespace OR child.relkind NOT IN ('p','r') OR child.relrowsecurity)
        AND (SELECT array_agg(a.attname::text ORDER BY a.attname::text) FROM pg_attribute a
            WHERE a.attrelid=c.oid AND a.attnum>0 AND NOT a.attisdropped AND a.attgenerated='')
           =ARRAY(SELECT unnest(string_to_array('$cols',',')) ORDER BY 1)
        AND NOT EXISTS (SELECT FROM pg_attribute a WHERE a.attrelid=c.oid AND a.attnum>0 AND NOT a.attisdropped
            AND (a.attgenerated<>'' OR a.attidentity<>'' OR a.atttypid NOT IN
            ('date'::regtype,'int2'::regtype,'int4'::regtype,'int8'::regtype,'numeric'::regtype,
             'timestamptz'::regtype,'text'::regtype,'bpchar'::regtype,'varchar'::regtype,'bool'::regtype,'jsonb'::regtype)))
    ) THEN RAISE EXCEPTION 'schema'; END IF;"
  if [[ $mode == --backup ]]; then
    copies+="\copy (SELECT $cols FROM public.$rel) TO PROGRAM 'gzip -1 -n > $file' WITH (FORMAT binary)"$'\n'
  else
    guard+="
    IF EXISTS (SELECT FROM public.$rel LIMIT 1) THEN RAISE EXCEPTION 'not empty'; END IF;"
    copies+="\copy public.$rel ($cols) FROM PROGRAM 'gzip -dc -- $file' WITH (FORMAT binary)"$'\n'
  fi
done
common="
DO \$guard\$
BEGIN
  IF current_setting('server_version_num')::int/10000<>14 OR current_setting('server_encoding')<>'UTF8'
    OR inet_server_addr() IS NOT NULL OR to_regnamespace('jkc_identity') IS NOT NULL
    OR to_regclass('public.jkc_ingest_job') IS NOT NULL THEN RAISE EXCEPTION 'scope'; END IF;
  $guard
END \$guard\$;
SELECT encode(sha256(convert_to(string_agg(c.relname||'.'||a.attname||':'||a.atttypid::text||':'||a.atttypmod::text,
  ',' ORDER BY c.relname COLLATE \"C\", a.attname COLLATE \"C\"),'UTF8')),'hex') AS shape
 FROM pg_class c JOIN pg_attribute a ON a.attrelid=c.oid AND a.attnum>0 AND NOT a.attisdropped
 WHERE c.relnamespace='public'::regnamespace AND c.relname IN (${names:1}) \gset"
if [[ $mode == --backup ]]; then
  [[ $pin == pre-worker && ! -e "$image" && ! -L "$image" ]] || die fresh_destination
  export PGOPTIONS="$PGOPTIONS -c default_transaction_read_only=on"
  bytes=$(psql_m -c "SELECT sum(CASE WHEN c.relkind='p' THEN (SELECT sum(pg_total_relation_size(relid))
    FROM pg_partition_tree(c.oid) WHERE isleaf) ELSE pg_total_relation_size(c.oid) END)::bigint
    FROM pg_class c WHERE c.relnamespace='public'::regnamespace AND c.relname IN (${names:1})") || die storage_budget
  available=$(df --output=avail -B1 "$parent" | tail -1)
  [[ $bytes =~ ^[0-9]+$ ]] && ((available>=bytes*2+1073741824)) || die storage_budget
  mkdir -m 700 -- "$image" || die fresh_destination
  cd -- "$image"
  psql_m <<SQL >shape.sha256 || die snapshot
BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;
$common
SELECT :'shape';
$copies
COMMIT;
SQL
  grep -qxE '[0-9a-f]{64}' shape.sha256 || die shape
  sha256sum -- "${files[@]}" > SHA256SUMS
  sync -f .
  printf 'market_image_saved relations=%d pin=%s\n' "${#fields[@]}" "$(sha256sum SHA256SUMS | cut -d' ' -f1)"
else
  [[ $pin =~ ^[a-f0-9]{64}$ && $(stat -c %u:%a "$image") == "$(id -u):700" ]] || die private_image
  [[ $PGHOST =~ ^/tmp/jkc01-pg\.[A-Za-z0-9]{8}$ && $PGPORT == 25431 && $PGDATABASE == jkc_market_restore && $PGUSER == jkc_synthetic ]] || die disposable_only
  cd -- "$image"
  for file in "${files[@]}" SHA256SUMS; do
    [[ -f "$file" && ! -L "$file" && $(stat -c %u:%a "$file") == "$(id -u):600" ]] || die file_scope
  done
  [[ $(sha256sum SHA256SUMS | cut -d' ' -f1) == "$pin" ]] || die pin
  sha256sum -- "${files[@]}" | cmp -s - SHA256SUMS || die digest
  read -r shape <shape.sha256
  [[ $shape =~ ^[a-f0-9]{64}$ ]] || die shape
  psql_m <<SQL >/dev/null || die restore
BEGIN;
DO \$offline\$
BEGIN
  IF current_setting('listen_addresses')<>'' OR current_setting('data_directory')<>'$PGHOST/data'
    OR current_database()<>'jkc_market_restore' OR current_user<>'jkc_synthetic'
    OR current_setting('unix_socket_directories')<>'$PGHOST' THEN RAISE EXCEPTION 'isolated only'; END IF;
END \$offline\$;
$common
SELECT 1/(CASE WHEN :'shape'='$shape' THEN 1 ELSE 0 END);
$copies
COMMIT;
SQL
  printf 'market_image_restored relations=%d\n' "${#fields[@]}"
fi
