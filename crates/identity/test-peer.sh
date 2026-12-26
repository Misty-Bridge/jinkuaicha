#!/bin/bash
# Local Linux fixture only. Run in a private mount and network namespace.
set -euo pipefail
if [[ $# != 2 || "$(id -u)" != 0 || "$(readlink /proc/self/ns/mnt)" == "$(readlink /proc/1/ns/mnt)" || "$(readlink /proc/self/ns/net)" == "$(readlink /proc/1/ns/net)" ]]; then
  echo "Requires an isolated local namespace and two arguments: PostgreSQL 14 archive, Linux transfer test binary." >&2
  exit 2
fi
schema=$(realpath "$(dirname "$0")/migrations")
archive=$(realpath "$1")
testbin=$(realpath "$2")
mount --make-rprivate /
mount -t tmpfs -o size=250m,mode=755 tmpfs /run
work=/run/fixture
socket=/run/jkc-identity
install -d -m 0755 "$work"
install -d -m 0700 -o nobody "$work/data" "$socket"
tar -xJf "$archive" -C "$work" --no-same-owner
install -m 0755 "$testbin" "$work/synthetic-tests"
cd "$work"
as_test_user() {
  setpriv --reuid=nobody --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin LD_LIBRARY_PATH="$work/lib" "$@"
}
as_test_user bin/initdb -D data --no-locale --encoding=UTF8 -U fixture_owner -A peer >/dev/null
printf '%s\n' 'CREATE ROLE jkc_migrate LOGIN NOSUPERUSER NOCREATEDB NOCREATEROLE;' 'CREATE DATABASE jkc_identity;' | as_test_user bin/postgres --single -D data postgres >/dev/null
{
  sed -e '/^--/d' "$schema/0001_identity.sql" "$schema/0002_management.sql" "$schema/0003_sync_mail.sql" | tr '\n' ' '
  echo
  echo 'REVOKE CREATE ON SCHEMA public FROM PUBLIC;'
  echo 'GRANT USAGE ON SCHEMA jkc_identity TO jkc_migrate;'
  echo 'GRANT INSERT(id,email,nickname,state,password_hash,last_login) ON jkc_identity.accounts TO jkc_migrate;'
  echo 'GRANT INSERT(account_id,source,source_role,source_status,snapshot,confirmed,source_revision) ON jkc_identity.legacy TO jkc_migrate;'
  echo 'GRANT INSERT(account_id,fund_code,added_at) ON jkc_identity.watchlist TO jkc_migrate;'
  echo 'GRANT INSERT(account_id,prefs) ON jkc_identity.settings TO jkc_migrate;'
  echo 'GRANT SELECT (account_id) ON jkc_identity.watchlist,jkc_identity.settings TO jkc_migrate;'
  echo 'GRANT SELECT (id,email) ON jkc_identity.accounts TO jkc_migrate;'
  echo 'GRANT SELECT (account_id,snapshot,confirmed,source_revision) ON jkc_identity.legacy TO jkc_migrate;'
} | as_test_user bin/postgres --single -D data jkc_identity >/dev/null
printf '%s\n' 'local jkc_identity jkc_migrate peer map=synthetic' 'local all all reject' >data/pg_hba.conf
echo 'synthetic nobody jkc_migrate' >data/pg_ident.conf
printf '%s\n' "listen_addresses=''" "unix_socket_directories='$socket'" "port=55439" "jkc.synthetic='fixture'" >>data/postgresql.conf
touch "$socket/isolated-fixture"
as_test_user bin/pg_ctl -D data -l data/fixture.log -w start
trap 'as_test_user bin/pg_ctl -D data -m fast -w stop' EXIT
as_test_user JKC_TRANSFER_TARGET=local-peer ./synthetic-tests --include-ignored --test-threads=1
