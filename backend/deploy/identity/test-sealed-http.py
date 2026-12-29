"""Deployment acceptance with a disposable socket, synthetic sources and the shipping executables.
No SMTP daemon or live backend. All negative checks use the same isolated database.
"""
import ctypes
import http.client
import json
import os
import pwd
import resource
import secrets
import socket
import struct
import subprocess as sp
import sys
import time
import uuid
import zlib
from pathlib import Path

if (not __debug__ or os.geteuid() or resource.getrlimit(resource.RLIMIT_CORE)[0] != 0
        or os.readlink('/proc/self/ns/net') == os.readlink('/proc/1/ns/net')
        or set(name for _, name in socket.if_nameindex()) != {'lo'}
        or os.environ.get('PGDATABASE') != 'jkc_identity_v4'
        or os.environ.get('PGUSER') != 'jkc_synthetic' or os.environ.get('PGPORT') != '25431'
        or not Path(os.environ['PGHOST']).resolve().as_posix().startswith('/tmp/jkc01-pg.')):
    sys.exit('requires isolated network, empty test PG14, and disabled core files')

steps = 0
expected = '29,23,97,8,0,0,0,0'
db = {k: os.environ[k] for k in ('PGHOST', 'PGPORT', 'PGDATABASE', 'PATH')}
db['LD_LIBRARY_PATH'] = os.environ.get('LD_LIBRARY_PATH', '')
guest = pwd.getpwnam('nobody')
unprivileged = dict(user=guest.pw_uid, group=guest.pw_gid, extra_groups=[], cwd=db['PGHOST'])


def check(condition):
    global steps
    if not condition:
        raise AssertionError
    steps += 1


def sql(statement='', args=(), denied=False):
    p = sp.run(['psql', '-XqAtw', '-v', 'ON_ERROR_STOP=1', '-U', 'jkc_synthetic', *args],
               input=statement.encode(), capture_output=True, env=db, timeout=8)
    check((p.returncode != 0) == denied)
    if not denied:
        return p.stdout.decode().strip()


def phase(name, denied=False):
    res = sql(args=['-v', 'phase=' + name, '-f', 'phase.sql'], denied=denied)
    if not denied:
        return json.loads(res.splitlines()[-1])


def generated(password):
    # Generate fresh test-only bcrypt inputs. No file, CLI argument, or fixed secret.
    crypt = ctypes.CDLL('libcrypt.so.1')
    crypt.crypt_gensalt_rn.restype = ctypes.c_char_p
    crypt.crypt_gensalt_rn.argtypes = [ctypes.c_char_p, ctypes.c_ulong, ctypes.c_char_p,
                                       ctypes.c_int, ctypes.c_char_p, ctypes.c_int]
    salt = crypt.crypt_gensalt_rn(b'$2b$', 4, secrets.token_bytes(16), 16, ctypes.create_string_buffer(128), 128)
    crypt.crypt.restype = ctypes.c_char_p
    crypt.crypt.argtypes = [ctypes.c_char_p, ctypes.c_char_p]
    check(salt and salt.startswith(b'$2b$04$'))
    result = crypt.crypt(password.encode(), salt)
    check(result and len(result) == 60)
    return result.decode('ascii')


def pixel():
    def block(key, content):
        return (struct.pack('!I', len(content)) + key + content +
                struct.pack('!I', zlib.crc32(key + content)))
    return (bytes.fromhex('89504e470d0a1a0a') +
            block(b'IHDR', struct.pack('!IIBBBBB', 1, 1, 8, 6, 0, 0, 0)) +
            block(b'IDAT', zlib.compress(bytes([0, 1, 2, 3, 255]))) + block(b'IEND', b''))


def generate():
    passwords = [secrets.token_urlsafe(20) for _ in range(29)]
    rows = []
    for i in range(29):
        profile = dict(id=str(uuid.uuid4()), email=f'isolated-{i}@example.invalid',
                       nickname='sample', role='user', status='active', avatar_ref=None,
                       created_at='2024-09-21T02:03:04+00:00', last_login=None,
                       fund_favorites=[], user_watchlist=[], settings=None)
        rows.append(dict(profile=profile, confirmed=i < 23,
                         credential=generated(passwords[i]) if i < 23 else None))
    for n in range(97):
        rows[n % 8]['profile']['fund_favorites'].append(
            dict(fund_code=str(580000 + n), added_at='2025-02-03T01:02:03+00:00'))
    return rows, passwords


def transfer(rows, action, generation=0, denied=False):
    cmd = [db['PGHOST'] + '/import-test', '--' + action]
    if action != 'check':
        cmd.extend(['--expect', expected, '--generation', str(generation)])
    data = dict(users=29, profiles=29, verified=23, favorites=97, owners=8,
                settings=0, mfa=0, rows=rows)
    p = sp.run(cmd, input=json.dumps(data).encode(), env=dict(db, PGUSER='jkc_v4_stage'),
               timeout=12, capture_output=True, **unprivileged)
    check((p.returncode != 0) == denied)
    check(len(p.stdout + p.stderr) < 700 and b'example.invalid' not in p.stdout + p.stderr
          and b'$2b$' not in p.stdout + p.stderr)
    if not denied:
        return json.loads(p.stdout)


def dry_and_seal(rows, passwords):
    check(phase('open-import')['import_enabled'])
    check(transfer(rows, 'check')['added'] == 29)
    check(transfer(rows, 'apply')['generation'] == 1)
    check(transfer(rows, 'apply', 1)['changed'] == 0)
    phase('open-api', True)
    # Same totals, different content. The final source must replace the earlier baseline.
    rows[0]['profile']['fund_favorites'][0]['fund_code'] = '560999'
    old = passwords[0]
    passwords[0] = secrets.token_urlsafe(20)
    rows[0]['credential'] = generated(passwords[0])
    rows[1]['profile']['nickname'] = 'newer'
    check(transfer(rows, 'check')['changed'] == 2)
    transfer(rows, 'seal', 1, True)
    check(transfer(rows, 'apply', 1)['generation'] == 2)
    check(transfer(rows, 'seal', 2)['sealed'])
    phase('hold')
    check(phase('retire-import')['import_withdrawn'])
    transfer(rows, 'check', denied=True)
    phase('open-import', True)
    check(phase('open-api')['api_enabled'])
    phase('open-mail', True)
    return old


def counts():
    return sql("""
        SELECT (SELECT count(*) FROM jkc_identity.accounts),
          (SELECT count(*) FROM jkc_identity.accounts WHERE state='active'),
          (SELECT count(*) FROM jkc_identity.accounts WHERE state='pending'),
          (SELECT count(*) FROM jkc_identity.accounts WHERE state='pending' AND password_hash IS NOT NULL),
          (SELECT count(*) FROM jkc_identity.watchlist),
          (SELECT count(DISTINCT account_id) FROM jkc_identity.watchlist),
          (SELECT count(*) FROM jkc_identity.sessions),
          (SELECT count(*) FROM jkc_identity.enrollment),
          (SELECT count(*) FROM jkc_identity.recovery),
          (SELECT count(*) FROM jkc_identity.mail_budget),
          (SELECT count(*) FROM jkc_identity.avatars),
          (SELECT count(*) FROM jkc_identity.settings),
          (SELECT count(*) FROM jkc_identity.accounts WHERE password_hash LIKE '$argon2id$%')
    """)


def run_service(rows, passwords, old, initial):
    with socket.socket() as port_check:
        port_check.bind(('127.0.0.1', 0))
        port = port_check.getsockname()[1]
    env = dict(db, PGUSER='jkc_v4_http', JKC_ROLE='identity', JKC_THREADS='2', JKC_PORT=str(port),
               JKC_IDENTITY_DATABASE_URL='dbname=jkc_identity_v4', JKC_IDENTITY_POOL='2',
               JKC_IDENTITY_AVATARS='1', JKC_IDENTITY_MAIL='0', JKC_IDENTITY_SIGNUP='0',
               JKC_IDENTITY_ADMIN_WRITE='0')
    p = sp.Popen([db['PGHOST'] + '/API-test'], stdin=sp.DEVNULL, stdout=sp.DEVNULL,
                 stderr=sp.DEVNULL, env=env, **unprivileged)

    def api(method, path, request=None, token=None, status=200):
        c = http.client.HTTPConnection('127.0.0.1', port, timeout=6)
        try:
            png = isinstance(request, bytes)
            payload = request if png else None if request is None else json.dumps(request).encode()
            headers = {'Content-Type': 'image/png' if png else 'application/json'}
            if token:
                headers['Authorization'] = 'Bearer ' + token
            c.request(method, '/api/v1/' + path, body=payload, headers=headers)
            r = c.getresponse()
            raw = r.read(1024 * 1024)
            if r.status != status:
                print('synthetic request', method, path.split('/')[0], 'expected', status, 'got', r.status,
                      file=sys.stderr)
            check(r.status == status)
            check(b'password_hash' not in raw and b'$argon2' not in raw and b'$2b$' not in raw)
            if status != 200:
                return
            if r.getheader('Content-Type', '').startswith('image/png'):
                check(r.getheader('Cache-Control', '').find('no-store') >= 0)
                return raw
            return json.loads(raw)['data']
        finally:
            c.close()

    def login(i, given=None, status=200):
        r = api('POST', 'auth/login', {'email': rows[i]['profile']['email'],
                                      'password': given or passwords[i]}, status=status)
        if status == 200:
            return r['token']

    try:
        for _ in range(100):
            if p.poll() is not None:
                raise RuntimeError
            try:
                flags = api('GET', 'auth/capabilities')
                break
            except ConnectionRefusedError:
                time.sleep(.05)
        else:
            raise TimeoutError
        check(flags['avatars'] and not any(flags[k] for k in ('registration', 'recovery', 'management')))
        api('POST', 'auth/register', {'email': 'signup@example.invalid',
                                     'password': secrets.token_urlsafe(20)}, status=403)
        api('POST', 'auth/recover', {'email': rows[0]['profile']['email']}, status=503)
        api('GET', 'auth/me', status=401)
        login(23, status=401)
        login(0, old, 401)
        first, second = login(0), login(1)
        check(api('GET', 'auth/me', token=second)['nickname'] == 'newer')
        check(api('GET', 'auth/me', token=first)['nickname'] == ('sample' if initial else 'verified'))
        check(api('GET', 'auth/me', token=first)['has_avatar'] != initial)
        first_codes = {r['fund_code'] for r in api('GET', 'watchlist', token=first)}
        check(len(first_codes) == 13 and '560999' in first_codes and '580000' not in first_codes)
        check(not any(r['fund_code'] in first_codes for r in api('GET', 'watchlist', token=second)))
        api('GET', 'auth/avatar', token=second, status=404)
        if initial:
            check(api('PATCH', 'auth/me', {'nickname': 'verified'}, first)['nickname'] == 'verified')
            check(api('POST', 'watchlist', {'fund_code': '560991'}, first)['added'])
            check(not api('POST', 'watchlist', {'fund_code': '560991'}, first)['added'])
            check(not api('DELETE', 'watchlist/560991', token=second)['deleted'])
            check(api('DELETE', 'watchlist/560991', token=first)['deleted'])
            cfg = api('GET', 'settings', token=first)
            cfg.update(dark_mode='auto', columns_config=['nav'])
            check(api('PUT', 'settings', cfg, first) == cfg)
            api('PUT', 'auth/avatar', pixel(), first)
        check(api('GET', 'settings', token=first)['dark_mode'] == 'auto')
        check(api('GET', 'settings', token=second)['dark_mode'] == 'light')
        check(api('GET', 'auth/avatar', token=first).startswith(bytes.fromhex('89504e470d0a1a0a')))
        api('GET', 'auth/avatar', token=second, status=404)
        api('GET', 'auth/avatar', status=401)
        for k in (first, second):
            api('POST', 'auth/logout', token=k)
            api('GET', 'auth/me', token=k, status=401)
    finally:
        if p.poll() is None:
            p.terminate()
        try:
            p.wait(timeout=5)
        except sp.TimeoutExpired:
            p.kill()
            p.wait(timeout=4)
            raise


def run():
    rows, passwords = generate()
    old = dry_and_seal(rows, passwords)
    check(counts() == '29|23|6|0|97|8|0|0|0|0|0|0|0')
    for initial in (True, False):
        run_service(rows, passwords, old, initial)
        check(counts() == '29|23|6|0|97|8|0|0|0|0|1|1|2')
        held = phase('hold')
        check(not held['api_enabled'] and not held['mail_enabled'] and held['import_withdrawn'])
        phase('open-import', True)
        if initial:
            check(phase('open-api')['api_enabled'])
    print('synthetic import, retirement, login, account operations and restart passed', steps)


try:
    run()
except Exception as exc:
    tb = exc.__traceback__
    while tb.tb_next and tb.tb_next.tb_frame.f_code.co_name != 'check':
        tb = tb.tb_next
    print('isolated check failed', steps + 1, 'line', tb.tb_lineno, type(exc).__name__, file=sys.stderr)
    sys.exit(2)
