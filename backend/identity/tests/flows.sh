#!/usr/bin/env bash
# Build with BUILD_TESTING=ON and pass the resulting identity test executable.
set -euo pipefail
prog="$(realpath "${1:?path to jkc_identity_test}")"
cd "$(dirname "$0")"
source ../../deploy/tests/private-pg.sh
psql01 -f ../schema.sql > /dev/null
PGOPTIONS="-c client_min_messages=warning" psql01 -f ../schema.sql >/dev/null
psql01 -c 'REVOKE CREATE ON SCHEMA public FROM PUBLIC; CREATE ROLE jkc_http_test LOGIN; CREATE ROLE jkc_mail_test LOGIN; CREATE ROLE jkc_import_test LOGIN;'
psql01 -v api_role=jkc_http_test -v mail_role=jkc_mail_test -v import_role=jkc_import_test -f ../grants.sql
psql01 -c 'GRANT UPDATE(role) ON jkc_identity.accounts TO jkc_http_test'
ulimit -c 0
JKC_MAIL_PUBLIC_ORIGIN=https://www.example.invalid timeout 45 "$prog"
