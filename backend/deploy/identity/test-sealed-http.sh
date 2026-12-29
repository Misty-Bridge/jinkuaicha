#!/usr/bin/env bash
# Run under unshare --net. The generated accounts never leave this process tree.
set -euo pipefail
umask 077
ulimit -c 0
[[ $EUID -eq 0 && $(readlink /proc/self/ns/net) != $(readlink /proc/1/ns/net) ]]
[[ $(ip -o link show | wc -l) == 1 ]]
ip link set dev lo up
importer="$(realpath "$1")"
server="$(realpath "$2")"
[[ -x "$server" && -x "$importer" ]]
cd "$(dirname "$0")"
source ../tests/private-pg.sh
[[ "$PGDATABASE" == postgres && "$PGUSER" == jkc_synthetic ]]
psql01 -c 'CREATE DATABASE jkc_identity_v4'
export PGDATABASE=jkc_identity_v4
psql01 -f bootstrap.sql >/dev/null
install -m0555 "$importer" "$PGHOST/import-test"
install -m0555 "$server" "$PGHOST/API-test"
python3 -IB test-sealed-http.py
