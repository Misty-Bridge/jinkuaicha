"""Exercise actual systemd DynamicUser and PG14 peer authentication using synthetic input only."""
import http.client
import json
import os
import pwd
import re
import resource
import secrets
import socket
import stat
import subprocess as sp
import sys
import time
import uuid
from pathlib import Path

DB = 'jkc_identity_v4'
STAGE = 'jkc_v4_stage'
API = 'jkc_v4_http'


def require(ok, failure='check'):
    if not ok:
        raise ValueError(failure)


def under_peer():
    """Runs under DynamicUser. Only the test socket and selected executable are mounted."""
    sock = Path(os.environ['PGHOST'])
    me = pwd.getpwuid(os.geteuid()).pw_name
    require(me in (STAGE, API) and me == os.environ.get('PGUSER'), 'peer')
    require(not os.geteuid() == 0 and sock.stat().st_uid == os.geteuid(), 'uid')
    require(re.fullmatch('/run/jkc-peer-[a-f0-9]{12}', str(sock)) and stat.S_IMODE(sock.stat().st_mode) == 0o700, 'runtime')
    require((sock / '.s.PGSQL.25431').is_socket(), 'socket')
    require([line.split(':')[0].strip() for line in Path('/proc/net/dev').read_text().splitlines()[2:]] == ['lo'], 'network')
    require(resource.getrlimit(resource.RLIMIT_CORE)[0] == 0, 'core')
    cgroup = Path('/sys/fs/cgroup') / Path('/proc/self/cgroup').read_text().split('::')[-1].strip().lstrip('/')
    require(int((cgroup / 'memory.swap.max').read_text()) == 0, 'swap')
    require(int((cgroup / 'memory.max').read_text()) <= 128 * 1048576, 'cap')
    for client in (STAGE, API):
        q = 'SELECT inet_client_addr() IS NULL AND current_user=session_user'
        call = sp.run([str(sock / 'psql-test'), '-XqAtw', '-U', client, '-c', q],
                      stdin=sp.DEVNULL, capture_output=True, timeout=5)
        require((call.returncode == 0) == (client == me), 'principal')
        if client == me:
            require(call.stdout.strip() == b't', 'socket')
    if me == STAGE:
        require(sys.argv[1] in ('check', 'apply', 'seal'), 'mode')
        args = [str(sock / 'import-test'), '--' + sys.argv[1]]
        if sys.argv[1] != 'check':
            args.extend(['--expect', '1,0,1,1,0,0,0,0', '--generation',
                         '0' if sys.argv[1] == 'apply' else '1'])
        # No conversion to a seekable file, command line or environment variable.
        done = sp.run(args, stdin=sys.stdin.buffer, capture_output=True, timeout=12)
        require(done.returncode == 0 and len(done.stdout) < 600, 'import')
        report = json.loads(done.stdout)
        if sys.argv[1] == 'check':
            require(report['added'] == 1, 'preview')
        else:
            require(report['generation'] == 1 and report['sealed'] == (sys.argv[1] == 'seal'), 'phase')
    else:
        require(sys.argv[1] == 'http', 'mode')
        with socket.socket() as available:
            available.bind(('127.0.0.1', 0))
            port = available.getsockname()[1]
        env = dict(os.environ, JKC_ROLE='identity', JKC_THREADS='2', JKC_PORT=str(port),
                   JKC_IDENTITY_DATABASE_URL='dbname=' + DB, JKC_IDENTITY_POOL='2',
                   JKC_IDENTITY_AVATARS='1', JKC_IDENTITY_MAIL='0', JKC_IDENTITY_SIGNUP='0',
                   JKC_IDENTITY_ADMIN_WRITE='0')
        p = sp.Popen([str(sock / 'API-test')], stdin=sp.DEVNULL, stdout=sp.DEVNULL,
                     stderr=sp.DEVNULL, env=env)
        try:
            for _ in range(60):
                require(p.poll() is None, 'server')
                c = http.client.HTTPConnection('127.0.0.1', port, timeout=4)
                try:
                    c.request('GET', '/api/v1/auth/capabilities')
                    r = c.getresponse()
                    require(r.status == 200, 'capabilities')
                    caps = json.loads(r.read(8192))['data']
                    require(caps['avatars'] and not caps['registration'] and not caps['recovery'], 'mail_off')
                    break
                except ConnectionRefusedError:
                    time.sleep(.08)
                finally:
                    c.close()
            else:
                raise ValueError('startup')
            for path, status in (('/readyz', 200), ('/api/v1/auth/me', 401)):
                c = http.client.HTTPConnection('127.0.0.1', port, timeout=4)
                try:
                    c.request('GET', path)
                    require(c.getresponse().status == status, 'status')
                finally:
                    c.close()
        finally:
            if p.poll() is None:
                p.terminate()
            p.wait(timeout=6)
    ev = {k: int(v) for k, v in (line.split() for line in (cgroup / 'memory.events').read_text().splitlines())}
    require(not any(ev[k] for k in ('high', 'max', 'oom', 'oom_kill')), 'pressure')
    require(int((cgroup / 'memory.swap.current').read_text()) == 0, 'swap')
    print('accepted')


def fixture():
    require(not os.geteuid() and os.environ.get('PGDATABASE') == DB and
            os.environ.get('PGPORT') == '25431' and os.environ.get('PGUSER') == 'jkc_synthetic', 'fixture')
    require(os.readlink('/proc/self/ns/net') != os.readlink('/proc/1/ns/net')
            and set(n for _, n in socket.if_nameindex()) == {'lo'}, 'network')
    pg = Path(os.environ['PGHOST'])
    require(pg == pg.resolve() and re.fullmatch(r'/tmp/jkc01-pg\.[A-Za-z0-9]{8}', str(pg)), 'pg')
    require(pg.stat().st_uid == pwd.getpwnam('nobody').pw_uid, 'owner')

    def phase(name):
        p = sp.run(['psql', '-XqAtw', '-v', 'ON_ERROR_STOP=1', '-v', 'phase=' + name, '-f', 'phase.sql'],
                   stdin=sp.DEVNULL, capture_output=True, timeout=8)
        require(not p.returncode, 'phase')
        return json.loads(p.stdout.splitlines()[-1])

    def run(role, action, stream=b''):
        unit = 'jkc-peer-' + secrets.token_hex(6)
        target = Path('/run') / unit
        require(not target.exists(), 'conflict')
        mounted = ['.s.PGSQL.25431', 'psql-test', 'public-lib', 'probe.py',
                   'import-test' if role == STAGE else 'API-test']
        opts = ['User=' + role, 'DynamicUser=yes', 'RuntimeDirectory=' + unit, 'RuntimeDirectoryMode=0700',
                'PrivateNetwork=yes', 'RestrictAddressFamilies=AF_UNIX' + (' AF_INET' if role == API else ''),
                'PrivateTmp=yes', 'PrivateDevices=yes', 'NoNewPrivileges=yes', 'ProtectSystem=strict',
                'ProtectHome=yes', 'ProtectKernelModules=yes', 'ProtectKernelTunables=yes',
                'RestrictSUIDSGID=yes', 'CapabilityBoundingSet=', 'ProtectControlGroups=yes',
                'MemoryHigh=96M', 'MemoryMax=128M', 'MemorySwapMax=0', 'CPUQuota=40%', 'LimitCORE=0',
                'TasksMax=24', 'UMask=0077', 'RuntimeMaxSec=28s', 'TimeoutStopSec=6s',
                'KillMode=control-group', 'Restart=no', 'StandardError=null']
        for part in mounted:
            opts.append('BindReadOnlyPaths=' + str(pg / part) + ':' + str(target / part))
        args = ['systemd-run', '--quiet', '--no-ask-password', '--collect', '--pipe', '--wait', '--unit=' + unit]
        args.extend(k for opt in opts for k in ('-p', opt))
        args.extend(['--setenv=PGHOST=' + str(target), '--setenv=PGPORT=25431', '--setenv=PGUSER=' + role,
                     '--setenv=PGDATABASE=' + DB, '--setenv=LD_LIBRARY_PATH=' + str(target / 'public-lib'),
                     '/usr/bin/python3', '-IB', str(target / 'probe.py'), action])
        completed = sp.run(args, input=stream, capture_output=True, timeout=38)
        if completed.returncode or completed.stdout.strip() != b'accepted':
            msg = completed.stdout.strip()
            if re.fullmatch(b'blocked [a-z_]{2,18} [0-9]{1,4}', msg):
                print(msg.decode())
            print('isolated unit did not pass', action, completed.returncode)
            raise ValueError('peer_unit')
        require(not target.exists(), 'cleanup')

    record = dict(id=str(uuid.uuid4()), email='peer@example.invalid', nickname='sample',
                  role='user', status='active', avatar_ref=None, created_at='2025-01-01T00:00:00Z',
                  last_login=None, fund_favorites=[dict(fund_code='560900', added_at='2025-01-05T00:00:00Z')],
                  user_watchlist=[], settings=None)
    stream = json.dumps(dict(users=1, profiles=1, verified=0, favorites=1, owners=1, settings=0, mfa=0,
                             rows=[dict(profile=record, confirmed=False, credential=None)])).encode()
    require(phase('open-import')['import_enabled'])
    for action in ('check', 'apply', 'seal'):
        run(STAGE, action, stream)
    require(phase('hold')['import_sealed'])
    require(phase('retire-import')['import_withdrawn'])
    require(phase('open-api')['api_enabled'])
    run(API, 'http')
    summary = phase('hold')
    require(not summary['application_connections'] and not summary['api_enabled'] and not summary['mail_enabled'])
    print('isolated PG14 peer, three importer transitions and private HTTP checks passed')


try:
    if len(sys.argv) == 1:
        fixture()
    else:
        under_peer()
except BaseException as exc:
    tb = exc.__traceback__
    while tb.tb_next and tb.tb_next.tb_frame.f_code.co_name != 'require':
        tb = tb.tb_next
    # Never copy exception messages, request bodies, DSNs or child stderr.
    print('blocked', 'guard' if type(exc) is ValueError else 'runtime', tb.tb_lineno)
    sys.exit(2)
