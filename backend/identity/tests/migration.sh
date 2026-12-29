#!/usr/bin/env bash
# Offline, generated fixtures. No account source or credentials are used.
set -euo pipefail
umask 077
ulimit -c 0
binary="$(realpath "${1:?path to jkc_identity_import}")"
cd "$(dirname "$0")"
source ../../deploy/tests/private-pg.sh
psql01 -f ../schema.sql >/dev/null
psql01 -c 'REVOKE CREATE ON SCHEMA public FROM PUBLIC; CREATE ROLE jkc_http_test LOGIN; CREATE ROLE jkc_mail_test LOGIN; CREATE ROLE jkc_import_test LOGIN;'
psql01 -v api_role=jkc_http_test -v mail_role=jkc_mail_test -v import_role=jkc_import_test -f ../grants.sql
install -m 0555 "$binary" "$PGHOST/import-test"
python3 -IB migration.py
