#!/usr/bin/env bash
# This wrapper accepts only the Rust test harness, never the data-transfer executable.
set -euo pipefail
if [[ $# != 2 || $(id -u) != 0 || $(readlink /proc/self/ns/mnt) == $(readlink /proc/1/ns/mnt) || $(readlink /proc/self/ns/net) == $(readlink /proc/1/ns/net) ]]; then
  echo 'Usage in a disposable mount and network namespace: bash test-closing.sh PG14_TXZ TRUSTED_TEST_ELF' >&2
  exit 2
fi
archive=$(realpath "$1")
test_elf=$(realpath "$2")
mount --make-rprivate /
mount -t tmpfs -o size=320m,mode=755 tmpfs /run
ip link set lo up
cd /run
mkdir pg
tar -xJf "$archive" -C pg --no-same-owner
install -m 0755 "$test_elf" fixture
install -d -m 0700 -o nobody data
run=(setpriv --reuid=nobody --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin HOME=/run/data)
pg=("${run[@]}" LD_LIBRARY_PATH=/run/pg/lib)
"${pg[@]}" pg/bin/postgres --version | grep ' 14\.'
"${run[@]}" ./fixture --list | grep -Fx 'synthetic: test'
"${pg[@]}" pg/bin/initdb -D data --no-locale -E UTF8 -U fixture_owner -A peer --auth-host=reject --no-sync >/dev/null
# No external interface exists here. Only the synthetic non-superuser can connect.
printf 'host jkc_market postgres 127.0.0.1/32 trust\nlocal all all reject\n' >data/pg_hba.conf
sql() {
  "${pg[@]}" pg/bin/postgres --single -D data "$1" >/dev/null 2>fixture-errors
  if grep -Eq 'ERROR:|FATAL:' fixture-errors; then echo 'Fixture setup failed' >&2; exit 1; fi
}
printf '%s\n' 'CREATE ROLE postgres LOGIN NOINHERIT;' 'CREATE DATABASE jkc_market;' 'GRANT CREATE ON DATABASE jkc_market TO postgres;' | sql postgres
echo 'REVOKE CREATE ON SCHEMA public FROM PUBLIC;' | sql jkc_market
ctl() { "${pg[@]}" pg/bin/pg_ctl -D data -w "$@" >/dev/null; }
trap 'if [[ -f data/postmaster.pid ]]; then ctl -m fast stop; fi' EXIT
ctl -l data/local.log -o "-h 127.0.0.1 -k /run/data -p 55432 -c shared_buffers=16MB -c max_connections=8" start
timeout 90 "${run[@]}" ./fixture --ignored --exact synthetic --test-threads=1
ctl -m fast stop
echo "DO \$\$ BEGIN IF to_regnamespace('closing_synthetic') IS NOT NULL THEN RAISE EXCEPTION 'unexpected commit'; END IF; END \$\$;" | sql jkc_market
echo 'PG14 synthetic closing regression and rollback passed'
