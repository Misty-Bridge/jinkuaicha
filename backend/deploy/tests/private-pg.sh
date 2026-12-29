#!/usr/bin/env bash
# In-memory tests use an isolated local PG14 only. No TCP or inherited connection settings.
set -euo pipefail
unset PGSERVICE PGDATABASE PGPASSWORD PGPASSFILE PGHOSTADDR PGSERVICEFILE PGOPTIONS
export PGPORT=25431 PGUSER=jkc_synthetic PGDATABASE=postgres PGCONNECT_TIMEOUT=3
export PGHOST
PGHOST="$(mktemp -d /tmp/jkc01-pg.XXXXXXXX)"
owner=()
if [[ "$(id -u)" = 0 ]]; then
  chown nobody "$PGHOST"
  owner=(runuser -u nobody -- env "PATH=$PATH" "LD_LIBRARY_PATH=${LD_LIBRARY_PATH:-}")
fi
pg_ctl_path="$(command -v pg_ctl)"
dbdir="$PGHOST/data"
cleanup() {
  if [[ -f "$dbdir/postmaster.pid" ]]; then
    "${owner[@]}" "$pg_ctl_path" -D "$dbdir" -w -t 12 -m fast stop >/dev/null || { echo 'isolated pg stop failed' >&2; return 1; }
  fi
  if [[ "$PGHOST" =~ ^/tmp/jkc01-pg\.[a-zA-Z0-9]{8}$ && ! -L "$PGHOST" && -d "$PGHOST" ]]; then
    rm -rf -- "$PGHOST"
  fi
}
trap cleanup EXIT
[[ "$("$pg_ctl_path" --version)" == *" 14."* ]]
"${owner[@]}" "$(command -v initdb)" --locale=C --encoding=UTF8 --auth=trust -U "$PGUSER" -D "$dbdir" >/dev/null
"${owner[@]}" "$pg_ctl_path" -D "$dbdir" -w -t 15 -l "$PGHOST/pg.log" -o "-c listen_addresses='' -k $PGHOST -p $PGPORT -c shared_buffers=16MB -c max_connections=18 -c autovacuum_naptime=1h -c autovacuum_analyze_scale_factor=0.05 -c jit=off -c log_min_error_statement=panic" start >/dev/null
psql01() { psql -XAtq -v ON_ERROR_STOP=1 "$@"; }
[[ "$(psql01 -c "SELECT current_setting('server_version_num')::int/10000")" == 14 ]]
