#!/usr/bin/env bash
# Synthetic lock only. Never opens the operational gate directory or contacts any service.
set -euo pipefail
umask 077
[[ $(id -u) == 0 ]] || { echo 'requires isolated root fixture with a nobody account' >&2;exit 2; }
cd "$(dirname "$0")/../.."
work=$(mktemp -d /tmp/jkc-gate-case-XXXXXXXX)
[[ "$work" =~ ^/tmp/jkc-gate-case-[a-zA-Z0-9]{8}$ ]]
cleanup() {
    [[ "$(realpath -e "$work")" == "$work" && ! -L $work ]] || exit 2
    rm -rf -- "$work"
}
trap cleanup EXIT
chmod 0755 "$work"
g++ -std=c++20 -O1 -Wall -Wextra -Werror -Wpedantic -DJKC_GATE_FIXTURE=1 \
    deploy/market/writer-gate.cpp -lcrypto -o "$work/check"
chmod 0555 "$work/check"
python3 -IB - "$work" <<'PY'
from pathlib import Path
import os,pwd,re,select,subprocess as sp,sys
base=Path(sys.argv[1])
assert re.fullmatch('/tmp/jkc-gate-case-[a-zA-Z0-9]{8}',str(base))
target=base/'check'
user=pwd.getpwnam('nobody')
env={'PATH':'/usr/bin:/bin','JKC_GATE_FIXTURE_DIR':str(base),'LC_ALL':'C'}
options=dict(env=env,cwd=base,user=user.pw_uid,group=user.pw_gid,extra_groups=[],close_fds=True)
args=['--','/usr/bin/python3','-IB','-c','import sys,os;print(os.getpid(),flush=True);sys.stdin.readline()']
checks=0
def run(which,side,want=0,command=args):
    global checks
    p=sp.run([target,which,side,*command],input=b'',timeout=4,capture_output=True,**options)
    assert p.returncode==want,(which,side,p.returncode,p.stderr)
    checks+=1
    return p.stdout.decode().strip()
pins={s:run('--pin',s) for s in ('legacy','market','maintenance')}
assert len(set(pins.values()))==3 and all(re.fullmatch('[0-9a-f]{64}',v) for v in pins.values())
owner=base/'owner'
lock=base/'writer.lock'
def publish(s):
    temp=base/'next'
    if s is None:
        data='pause\n'
    else:
        data='jkc.writer.gate.v1 '+s+' '+pins[s]+'\n'
    temp.write_text(data)
    temp.chmod(0o444)
    os.replace(temp,owner)
def start(side):
    p=sp.Popen([target,'--exec',side,*args],stdin=sp.PIPE,stdout=sp.PIPE,stderr=sp.PIPE,**options)
    try:
        assert select.select([p.stdout],[],[],4)[0]
        assert p.stdout.readline().strip()==str(p.pid).encode()
        return p
    except:
        if p.poll() is None:p.terminate()
        p.wait(timeout=4)
        raise
def finish(p):
    p.communicate(input=b'stop\n',timeout=4)
    assert p.returncode==0
run('--check','legacy',78)
lock.touch(mode=0o444)
lock.chmod(0o444)
run('--check','legacy',78)
publish(None)
for k in pins:run('--exec',k,78)
publish('legacy')
run('--check','legacy')
run('--check','market',78)
run('--check','legacy',78,args+['unapproved'])
run('--check','unknown',78)
p=start('legacy')
try:
    run('--exec','legacy',75)
    run('--exec','market',75)
    publish('market')
    run('--exec','market',75)
finally:finish(p)
run('--exec','legacy',78)
run('--check','market')
p=start('market')
try:
    run('--exec','market',75)
    run('--exec','legacy',75)
    run('--exec','maintenance',75)
finally:finish(p)
publish('maintenance')
run('--exec','legacy',78)
run('--exec','market',78)
run('--exec','maintenance')
publish('legacy')
run('--exec','legacy')
owner.chmod(0o644)
run('--exec','legacy',78)
publish('legacy')
os.link(owner,base/'copied')
run('--exec','legacy',78)
owner.unlink()
owner.symlink_to('copied')
run('--exec','legacy',78)
publish('legacy')
lock.chmod(0o644)
run('--exec','legacy',78)
lock.chmod(0o444)
base.chmod(0o775)
run('--exec','legacy',78)
base.chmod(0o755)
run('--exec','legacy')
p=sp.run([target,'--exec','legacy',*args],input=b'',cwd=base,env=env,timeout=4,capture_output=True)
assert p.returncode==78
print('PASS',checks+1,'guard cases, verified PID retention, busy restart and reverse handoff')
PY
