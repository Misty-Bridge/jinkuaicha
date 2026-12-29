#!/usr/bin/env bash
# Explicit emergency rollback only. Revoke authority and drain all same-day writers first.
# Usage: revert-day.sh DAY PRIVATE_DIR BATCH_ID BEFORE_SHA256 AFTER_SHA256 DELTA_COUNT restore
set -euo pipefail
umask 077
ulimit -c 0
[[ $# = 7 && $1 =~ ^20[0-9]{2}-[0-9]{2}-[0-9]{2}$ && $3 =~ ^[A-Za-z0-9_.:-]{1,36}$ && $7 = restore ]] || exit 2
[[ $4 =~ ^[0-9a-f]{64}$ && $5 =~ ^[0-9a-f]{64}$ && $4 != "$5" && $6 =~ ^[1-9][0-9]{0,4}$ ]] || exit 2
[[ "$2" = /* && -d "$2" && ! -L "$2" && "$(realpath -e -- "$2")" = "$2" && "$(stat -c '%a:%u' -- "$2")" = "700:$EUID" ]] || exit 2
sqlroot="$(dirname "$(realpath -e -- "$0")")"
cd -- "$2"
for item in before after; do
  image="$1.$item.json"
  [[ -f "$image" && ! -L "$image" && "$(stat -c '%a:%u:%h' -- "$image")" = "400:$EUID:1" ]]
  [[ $(stat -c %s "$image") -ge 200 && $(stat -c %s "$image") -le 33554432 ]]
  pin="$4"; if [[ $item = after ]]; then pin="$5"; fi
  [[ $(sha256sum -- "$image" | cut -d' ' -f1) = "$pin" ]]
done
{
  cat <<'SQL'
\set ON_ERROR_STOP on
BEGIN ISOLATION LEVEL SERIALIZABLE;
SET LOCAL search_path=pg_catalog;
SET LOCAL DateStyle='ISO, YMD';
SET LOCAL TIME ZONE 'UTC';
SET LOCAL statement_timeout='6s';
SET LOCAL lock_timeout='120ms';
SET LOCAL idle_in_transaction_session_timeout='5s';
SET LOCAL max_parallel_workers_per_gather=0;
SET LOCAL row_security=off;
CREATE TEMP TABLE jkc_request(trade_day date NOT NULL, batch text NOT NULL, expected_changes int NOT NULL) ON COMMIT DROP;
INSERT INTO pg_temp.jkc_request VALUES(:'day',:'batch',:'delta');
CREATE TEMP TABLE jkc_input(label text PRIMARY KEY, encoded text NOT NULL) ON COMMIT DROP;
COPY pg_temp.jkc_input FROM STDIN;
SQL
  for item in before after; do
    printf '%s\t' "$item"
    base64 -w0 -- "$1.$item.json"
    printf '\n'
  done
  printf '%s\n' '\.'
  cat "$sqlroot/revert-day.sql"
} | PGAPPNAME=jkc_day_restore PGCONNECT_TIMEOUT=3 timeout 16s psql -XqAtw \
    -v ON_ERROR_STOP=1 -v "day=$1" -v "batch=$3" -v "delta=$6" >/dev/null 2>/dev/null || {
  echo 'restore not confirmed; compare both images before taking any action' >&2
  exit 2
}
printf 'day=%s changes=%d restored=1\n' "$1" "$6"
