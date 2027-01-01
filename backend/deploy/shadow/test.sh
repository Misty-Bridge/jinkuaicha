#!/usr/bin/env bash
# Rehearse only with an isolated test database and a verified market executable.
set -euo pipefail
umask 077
ulimit -c 0
binary="$(realpath "${1:?supply the preverified market executable}")"
sha="${2:?supply the approved checksum}"
[[ "$sha" =~ ^[0-9a-f]{64}$ && "$(sha256sum "$binary"|cut -d' ' -f1)" == "$sha" ]]
cd "$(dirname "$0")/../.."
python3 -IB deploy/shadow/test-http.py
source deploy/tests/private-pg.sh
[[ "$PGHOST" == /tmp/jkc01-pg.* && "$PGUSER" == jkc_synthetic && "$PGPORT" == 25431 ]]
export PGOPTIONS='-c client_min_messages=warning'
install -m 0555 "$binary" "$PGHOST/jkc_server"
install -m 0444 deploy/shadow/{probe.py,prepare.sql,withdraw.sql} storage/service-grants.sql "$PGHOST"
python3 -IB - <<'PY'
import sys,os,subprocess
sys.path.insert(0,'tests')
from market_http import seed_http
from pathlib import Path
class Fixture:
    @staticmethod
    def sql(s):
        p=subprocess.run(['psql','-XAtqw','-v','ON_ERROR_STOP=1'],input=s.encode(),stdout=subprocess.DEVNULL)
        if p.returncode: raise RuntimeError('fixture SQL')
assert os.environ['PGHOST'].startswith('/tmp/jkc01-pg.')
s=Path('storage/schema.sql').read_text()
s=s[:s.index("CREATE TABLE IF NOT EXISTS admin_audit_log (")]+s[s.index("CREATE TABLE IF NOT EXISTS fund_est_nav ("):]
s='\n'.join(l for l in s.splitlines() if not l.startswith('CREATE INDEX IF NOT EXISTS idx_alerts_active '))
Fixture.sql(s)
Fixture.sql('REVOKE CREATE ON SCHEMA public FROM PUBLIC; ALTER TABLE fund_daily ALTER COLUMN suspension_status SET DEFAULT \'trading\';')
seed_http(Fixture(),worker_tables=False)
PY
# Reproduce the exact CONNECT/TEMP distinction under test and verify that
# an unrelated table readable by PUBLIC prevents activating this role.
psql01 -c "GRANT SELECT ON public.fetch_progress TO PUBLIC"
if psql01 -f "$PGHOST/prepare.sql" >/dev/null 2>&1; then echo 'unexpected ACL success' >&2;exit 1;fi
[[ "$(psql01 -c "SELECT rolcanlogin FROM pg_roles WHERE rolname='jkc_b1_shadow'")" == f ]]
psql01 -f "$PGHOST/withdraw.sql" >/dev/null
psql01 -c "REVOKE SELECT ON public.fetch_progress FROM PUBLIC"
psql01 -f "$PGHOST/prepare.sql" >/dev/null
[[ "$(psql01 -c "SELECT has_database_privilege('jkc_b1_shadow',current_database(),'TEMP'),has_any_column_privilege('jkc_b1_shadow','public.fund_daily','UPDATE'),has_any_column_privilege('jkc_b1_shadow','public.fetch_progress','SELECT')")" == 't|f|f' ]]
if psql01 -f "$PGHOST/prepare.sql" >/dev/null 2>&1;then echo 'no role reuse' >&2;exit 1;fi
(
  cd "$PGHOST"
  "${owner[@]}" python3 -IB - <<'PY'
import os,sys
from pathlib import Path
sys.path.insert(0,os.environ['PGHOST'])
import probe
env={k:os.environ[k] for k in ('PATH','PGHOST','PGPORT','PGDATABASE','LD_LIBRARY_PATH')}
env.update(PGUSER=probe.ROLE, PGCONNECT_TIMEOUT='2', PGOPTIONS=probe.PG_FLAGS,
           JKC_PUBLIC_ORIGINS='https://www.example.invalid,https://example.invalid')
receipts=[]
result=probe.run(Path.cwd()/'jkc_server',env,lambda:None,("160001","510001"),trace=receipts.append)
assert len(receipts)==24
for i in range(12):
    a=receipts[2*i]
    b=receipts[2*i+1]['completed_request']
    assert b['stage']==a['shadow_read_stage'] and b['number']==a['number']==i+1
    assert b['http']==200 and b['json_mime'] and b['received_bytes']>0
    assert b['checkpoint']=='received' and b['uptime_us']>=a['uptime_us']
    assert b['process']['VmSwap']==0 and b['process']['cpu_us']>=a['process']['cpu_us']
    if i:assert a['uptime_us']-receipts[2*i-2]['uptime_us']>=1000000
    if i>=2:assert b['success_code'] and b['cors']
assert '/api/' not in str(receipts) and 'example.invalid' not in str(receipts)
print({k:v for k,v in result.items() if k not in ('lof','etf')})
assert result['lof_total']==412 and result['etf_total']==1764 and result['stopped']
PY
)
psql01 -f "$PGHOST/withdraw.sql" >/dev/null
[[ "$(psql01 -c "SELECT count(*) FROM pg_roles WHERE rolname='jkc_b1_shadow'")" == 0 ]]
echo 'PASS denied broad ACL, synthetic public-only RC checks, no role reuse, stop and revoke'
