#!/usr/bin/env bash
# Generated data only. All roles and sessions live on a disposable PG14 socket.
set -euo pipefail
umask 077
ulimit -c 0
binary="$(realpath "${1:?path to jkc_identity_import}")"
cd "$(dirname "$0")"
source ../tests/private-pg.sh
[[ "$PGDATABASE" == postgres && "$PGUSER" == jkc_synthetic ]]
psql01 -c 'CREATE DATABASE jkc_identity_v4'
export PGDATABASE=jkc_identity_v4
psql01 -f bootstrap.sql >/dev/null
install -m0555 "$binary" "$PGHOST/import-test"
python3 -IB test-deployment.py
