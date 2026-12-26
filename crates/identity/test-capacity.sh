#!/bin/bash
# Offline disposable Linux test. Supply verified archives and local test builds only.
set -euo pipefail
if [[ $# != 5 || "$(id -u)" != 0 || "$(readlink /proc/self/ns/mnt)" == "$(readlink /proc/1/ns/mnt)" || "$(readlink /proc/self/ns/net)" == "$(readlink /proc/1/ns/net)" ]]; then
  echo 'Needs a private mount + network namespace, PG14 txz, Node24 tgz, pg client tar, accounts server, synthetic bcrypt cost.' >&2
  exit 2
fi
root=$(realpath "$(dirname "$0")")
pg=$(realpath "$1")
node=$(realpath "$2")
modules=$(realpath "$3")
web=$(realpath "$4")
cost=$5
[[ $cost == 10 || $cost == 12 ]]
mount --make-rprivate /
mount -t tmpfs -o size=400m,mode=755 tmpfs /run
ip link set lo up
[[ $(ip -o link show | wc -l) == 1 ]]
d=/run/fixture
install -d -m 0755 "$d" /run/jkc-status
install -d -m 0700 -o daemon "$d/data"
install -d -m 0750 -o daemon -g nogroup /run/jkc-identity
install -d -m 0750 -o nobody -g nogroup /run/jkc-private
install -d -m 0700 -o nobody /run/jkc-mail
tar -xJf "$pg" -C "$d" --no-same-owner
tar -xzf "$node" -C "$d" --no-same-owner --strip-components=2 package/bin/node
install -m 0755 "$web" "$d/server"
install -m 0644 "$root/capacity.mts" "$d/"

tar -xf "$modules" --no-same-owner -C "$d" node_modules && chmod -R a+rX "$d/node_modules"
echo fixture_installed
cd "$d"
pguser(){ setpriv --reuid=daemon --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin LD_LIBRARY_PATH="$d/lib" "$@"; }
pguser bin/initdb -D data --no-locale --encoding=UTF8 -U fixture_owner -A peer >/dev/null
printf '%s\n' 'CREATE ROLE jkc_mail LOGIN NOINHERIT CONNECTION LIMIT 1;' 'CREATE ROLE jkc_accounts LOGIN NOINHERIT CONNECTION LIMIT 2;' 'CREATE DATABASE jkc_identity;' | pguser bin/postgres --single -D data postgres >/dev/null
{
  sed -e '/^--/d' "$root"/migrations/000{1_identity,2_management,3_sync_mail}.sql | tr '\n' ' '
  echo
  cat <<'SQL'
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE ON SCHEMA jkc_identity TO jkc_accounts,jkc_mail;
GRANT SELECT(id,email,state) ON jkc_identity.accounts TO jkc_mail;
GRANT SELECT,UPDATE(digest,expires_at,attempts,next_attempt) ON jkc_identity.enrollment,jkc_identity.recovery TO jkc_mail;
GRANT SELECT(id,email,nickname,password_hash,state,role,avatar_id),INSERT(id,email,password_hash,state),UPDATE(nickname,avatar_id,password_hash,state,last_login) ON jkc_identity.accounts TO jkc_accounts;
GRANT SELECT,INSERT,UPDATE(expires_at),DELETE ON jkc_identity.sessions TO jkc_accounts;
GRANT SELECT,INSERT(fund_code,account_id),DELETE ON jkc_identity.watchlist TO jkc_accounts;
GRANT SELECT,INSERT(account_id,prefs),UPDATE(prefs) ON jkc_identity.settings TO jkc_accounts;
GRANT SELECT(email,digest,expires_at,requested_at),INSERT(email),UPDATE(requested_at,digest,expires_at,attempts,next_attempt),DELETE ON jkc_identity.enrollment TO jkc_accounts;
GRANT SELECT(account_id,digest,expires_at,requested_at),INSERT(account_id),UPDATE(requested_at,digest,expires_at,attempts,next_attempt),DELETE ON jkc_identity.recovery TO jkc_accounts;
GRANT SELECT(account_id),INSERT(account_id,avatar_id) ON jkc_identity.account_closures TO jkc_accounts;
GRANT INSERT(event_id,actor_id,target_id,action,previous_role,previous_state,resulting_role,resulting_state,revoked_sessions) ON jkc_identity.audit TO jkc_accounts;
SQL
} | pguser bin/postgres --single -D data jkc_identity >/dev/null
printf '%s\n' 'local jkc_identity fixture_owner peer map=test' 'local jkc_identity jkc_accounts peer map=test' 'local all all reject' >data/pg_hba.conf
printf '%s\n' 'test daemon fixture_owner' 'test www-data jkc_accounts' >data/pg_ident.conf
printf '%s\n' "listen_addresses=''" "unix_socket_directories='/run/jkc-identity'" "port=55439" "log_statement='none'" "log_min_error_statement='panic'" >>data/postgresql.conf
pguser bin/pg_ctl -D data -l data/fixture.log -w start
cleanup(){
  if [[ -n ${server_pid:-} ]];then kill "$server_pid" 2>/dev/null || true; wait "$server_pid" || true; fi
  if [[ -n ${cg:-} ]];then rmdir "$cg"; fi
  pguser bin/pg_ctl -D data -m fast -w stop
}
trap cleanup EXIT
for lanes in 1 2 4; do
  cg=$(mktemp -d /sys/fs/cgroup/jkc03.XXXXXX)
  chmod 0755 "$cg"
  echo 150994944 >"$cg/memory.high"
  echo 184549376 >"$cg/memory.max"
  echo 0 >"$cg/memory.swap.max"
  echo '25000 100000' >"$cg/cpu.max"
  [[ $(cat "$cg/memory.swap.max") == 0 && -f $cg/memory.peak ]]
  awk '/MemAvailable/{print "available_kib=" $2}' /proc/meminfo
  echo "lanes=$lanes bcrypt_cost=$cost baseline_bytes=$(cat "$cg/memory.current")"
  (
    echo "$BASHPID" >"$cg/cgroup.procs"
    exec setpriv --reuid=www-data --regid=nogroup --clear-groups env -i PATH=/usr/bin:/bin \
     MALLOC_ARENA_MAX=2 MALLOC_MMAP_THRESHOLD_=131072 MALLOC_TRIM_THRESHOLD_=131072 \
     JKC_BIND=127.0.0.1:18194 JKC_SERVICE_MODE=accounts \
     DATABASE_URL='postgresql://jkc_accounts@localhost:55439/jkc_identity?host=/run/jkc-identity' ./server
  ) &
  server_pid=$!
  rc=0
  pguser ./node capacity.mts "$lanes" "$cg" "$cost" || rc=$?
  kill -0 "$server_pid" || rc=1
  pguser bin/pg_ctl -D data status >/dev/null || rc=1
  echo "peak_bytes=$(cat "$cg/memory.peak") current_bytes=$(cat "$cg/memory.current") swap_bytes=$(cat "$cg/memory.swap.current")"
  cat "$cg/memory.events" "$cg/cpu.stat"
  kill "$server_pid" || true
  wait "$server_pid" || true
  unset server_pid
  rmdir "$cg"
  unset cg
  [[ $rc == 0 ]] || exit 1
done
