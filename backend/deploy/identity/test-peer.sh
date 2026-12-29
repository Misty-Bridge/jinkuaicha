#!/usr/bin/env bash
# Disposable socket and transient peer identities. Use unshare --net on a local test machine.
set -euo pipefail
umask 077
ulimit -c 0
[[ $EUID -eq 0 && $(readlink /proc/self/ns/net) != $(readlink /proc/1/ns/net) ]]
[[ $(ip -o link show | wc -l) == 1 ]]
ip link set dev lo up
importer="$(realpath "$1")"
server="$(realpath "$2")"
[[ -x "$server" && -x "$importer" ]]
for name in jkc_v4_stage jkc_v4_http; do
  if getent passwd "$name" >/dev/null || getent group "$name" >/dev/null; then
    echo 'requires unused service identities' >&2
    exit 2
  fi
done
cd "$(dirname "$0")"
source ../tests/private-pg.sh
[[ "$PGDATABASE" == postgres && "$PGUSER" == jkc_synthetic ]]
psql01 -c 'CREATE DATABASE jkc_identity_v4'
export PGDATABASE=jkc_identity_v4
psql01 -f bootstrap.sql >/dev/null
# Replace trust only in the cluster just created by private-pg. Test peer before data.
[[ "$PGHOST" =~ ^/tmp/jkc01-pg\.[[:alnum:]]{8}$ && "$dbdir" == "$PGHOST/data" && ! -L "$dbdir" ]]
[[ $(psql01 -c 'SHOW hba_file') == "$dbdir/pg_hba.conf" ]]
[[ $(psql01 -c 'SHOW ident_file') == "$dbdir/pg_ident.conf" ]]
cat > "$dbdir/pg_hba.conf" <<'HBA'
local jkc_identity_v4 jkc_synthetic peer map=local_test_admin
local jkc_identity_v4 jkc_v4_http,jkc_v4_stage,jkc_v4_mail peer
local all all reject
HBA
echo 'local_test_admin root jkc_synthetic' > "$dbdir/pg_ident.conf"
"${owner[@]}" "$pg_ctl_path" -D "$dbdir" reload >/dev/null
psql01 -c "SELECT count(*) FROM pg_hba_file_rules WHERE error IS NOT NULL" | grep -qx 0
install -m0555 "$importer" "$PGHOST/import-test"
install -m0555 "$server" "$PGHOST/API-test"
install -m0555 "$(command -v psql)" "$PGHOST/psql-test"
install -m0444 test-peer.py "$PGHOST/probe.py"
# A build host can use a separate signed client sysroot.
mkdir -m0755 "$PGHOST/public-lib"
for file in "$importer" "$server" "$(command -v psql)"; do
  while read -r soname source; do
    [[ "$soname" =~ ^lib(pq|argon2)\.so\.[0-9]+$ && "$source" == /* && -f "$source" ]]
    install -m0444 "$source" "$PGHOST/public-lib/$soname"
  done < <(ldd "$file" | awk '/libpq\.so\.|libargon2\.so\./ {print $1, $3}')
done
python3 -IB test-peer.py
for name in jkc_v4_stage jkc_v4_http; do
  if getent passwd "$name" >/dev/null; then exit 3; fi
done
