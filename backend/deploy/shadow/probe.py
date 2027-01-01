#!/usr/bin/env python3
"""One-shot operator smoke test for the isolated, market-only executable.
No real traffic, credential acquisition, request bodies, user paths or writes.
"""
import datetime as dt
import math
import hashlib
import http.client
import json
import os
from pathlib import Path
import pwd
import re
import resource
import signal
import socket
import stat
import subprocess
import sys
import time

ROLE = 'jkc_b1_shadow'
PORT = 18191
PG_FLAGS = ('-c default_transaction_read_only=on -c statement_timeout=1800ms'
            ' -c lock_timeout=120ms -c idle_in_transaction_session_timeout=4000ms'
            ' -c max_parallel_workers_per_gather=0 -c work_mem=2MB')
MAX_BYTES = 512 * 1024


class Blocked(Exception):
    pass


def require(yes, reason):
    if not yes:
        raise Blocked(reason)


def no_duplicates(items):
    out = dict(items)
    require(len(out) == len(items), 'response_keys')
    return out


def invalid_number(_):
    raise Blocked('response_number')


def validate_elf(path, fingerprint):
    require(re.fullmatch('[0-9a-f]{64}', fingerprint), 'pin')
    st = path.lstat()
    require(stat.S_ISREG(st.st_mode) and st.st_uid == 0 and not st.st_mode & 0o6022, 'elf_permissions')
    require(st.st_nlink == 1 and 0 < st.st_size <= 32 * 1024 * 1024, 'elf_size')
    require(hashlib.sha256(path.read_bytes()).hexdigest() == fingerprint, 'elf_hash')


def local_guard(env):
    sql = """SELECT current_user='jkc_b1_shadow'
      AND inet_client_addr() IS NULL AND current_setting('transaction_read_only')='on'
      AND current_setting('statement_timeout')::interval<=interval '1800 milliseconds'
      AND current_setting('lock_timeout')::interval<=interval '120 milliseconds'
      AND current_setting('idle_in_transaction_session_timeout')::interval<=interval '4 seconds'
      AND current_setting('statement_timeout')<>'0' AND current_setting('lock_timeout')<>'0'
      AND current_setting('idle_in_transaction_session_timeout')<>'0'
      AND has_column_privilege('public.fund_daily','close','SELECT')
      AND NOT has_any_column_privilege('public.fund_daily','UPDATE')
      AND NOT has_schema_privilege('public','CREATE')
      AND to_regnamespace('jkc_identity') IS NULL
      AND current_setting('server_version_num')::int/10000=14
      AND (SELECT NOT rolsuper AND NOT rolcreatedb AND NOT rolcreaterole AND NOT rolreplication
          AND NOT rolbypassrls AND NOT rolinherit AND rolconnlimit=2
          AND shobj_description(oid,'pg_authid')='jkc:market-shadow:1'
          FROM pg_roles WHERE rolname=current_user)"""
    p = subprocess.run(['psql', '-XAtqw', '-v', 'ON_ERROR_STOP=1'], input=sql.encode(),
                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env, timeout=4)
    require(p.returncode == 0 and p.stdout.strip() == b't', 'pg_role')


def read(path, *, origin=None, measure=None):
    """Never log bodies, actual origins, cookie values, request paths or exception strings."""
    c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=3.5)
    start = time.monotonic()
    report = measure if measure is not None else {}
    try:
        headers = {'Accept':'application/json','Connection':'close'}
        if origin:
            headers['Origin']=origin
        c.request('GET',path,headers=headers)
        r=c.getresponse()
        size=r.getheader('Content-Length')
        valid_size=size is None or re.fullmatch(r'[0-9]{1,10}',size) is not None
        report.update(http=r.status, cookie=r.getheader('Set-Cookie') is not None,
                      json_mime=r.getheader('Content-Type','').split(';',1)[0].strip().lower()=='application/json',
                      announced_bytes=int(size) if valid_size and size is not None else None,
                      cors=(r.getheader('Access-Control-Allow-Origin')==origin) if origin else None)
        require(r.status==200,'http_status')
        require(not report['cookie'],'unexpected_cookie')
        require(report['json_mime'],'content_type')
        if origin and path.startswith('/api/v1/funds'):
            require(report['cors'],'cors')
        require(valid_size,'invalid_length')
        require(size is None or 0<int(size)<=MAX_BYTES,'announced_size')
        body=r.read(MAX_BYTES+1)
        report['received_bytes']=len(body)
        require(0<len(body)<=MAX_BYTES,'response_size')
        require(size is None or int(size)==len(body),'incomplete_body')
        try:
            doc=json.loads(body.decode('utf-8'),object_pairs_hook=no_duplicates,parse_constant=invalid_number)
        except (ValueError,RecursionError):
            raise Blocked('json_encoding') from None
        require(isinstance(doc,dict),'response_shape')
        if path.startswith('/api/v1/funds'):
            report['success_code']=type(doc.get('code')) is int and doc['code']==0
            require(report['success_code'],'semantic_code')
        return doc,round((time.monotonic()-start)*1000,1)
    except (TimeoutError,socket.timeout):
        raise Blocked('http_timeout') from None
    except http.client.IncompleteRead:
        raise Blocked('incomplete_body') from None
    except (OSError,http.client.HTTPException):
        raise Blocked('http_transport') from None
    finally:
        report['ms']=round((time.monotonic()-start)*1000,1)
        c.close()


def fingerprint(data):
    return hashlib.sha256(json.dumps(data,ensure_ascii=True,separators=(',',':'),
                                      sort_keys=True).encode()).hexdigest()


def project(rows):
    # The result contains no response body, individual price, code or name.
    fields = ('price','nav','premium_rate','volume','amount')
    dates = ('date','price_date','nav_date')
    digest = {}
    for key in fields:
        values = [r.get(key) for r in rows]
        require(all(v is None or (type(v) in (int,float) and math.isfinite(v)) for v in values), 'numeric')
        digest[key] = fingerprint([round(float(v),6) if v is not None else None for v in values])
    for key in dates:
        values = [r.get(key) for r in rows]
        for v in values:
            if v is not None:
                require(dt.date.fromisoformat(v).isoformat()==v,'date')
        digest[key] = fingerprint(values)
    return digest


def summary(meta, rows):
    t = dt.datetime.fromisoformat(meta['generated_at'])
    age = round((dt.datetime.now(dt.timezone.utc)-t).total_seconds(),3)
    require(t.utcoffset() == dt.timedelta(hours=8) and -2 <= age <= 90, 'clock')
    source = meta.get('data_type')
    require(source in ('realtime','closing'), 'market_state')
    day = dt.date.fromisoformat(meta['latest_trading_date']).isoformat()
    return dict(asof=t.isoformat(), age_s=age, day=day, phase=source,
                rt=meta.get('realtime_available') is True,
                batch=bool(meta.get('batch_id')),has_source_time=bool(meta.get('source_time')),
                dated_prices=sum(bool(r.get('price_date')) for r in rows),
                source_times=sum(bool(r.get('price_time')) for r in rows),
                estimates=sum(bool(r.get('est_batch_id')) for r in rows))


def board_checks(mode, once, code, *, filtered):
    root = '/api/v1/funds?filter_mode='+mode+'&size=3'
    doc = once(mode,root)
    total = doc['meta']['total']
    require(doc.get('code')==0 and type(total) is int and total>=6 and len(doc['data'])==3,'board')
    next_page=once(mode+'_page2',root+'&page=2')
    require(next_page.get('code')==0 and next_page['meta']['total']==total and
            next_page['meta']['page']==2 and len(next_page['data'])==3,'page2')
    rows=doc['data']+next_page['data']
    codes=[r['code'] for r in rows]
    require(len(set(codes))==6 and all(re.fullmatch('[0-9]{6}',c) for c in codes),'page_overlap')
    require(re.fullmatch('[0-9]{6}',code),'code')
    stats=dict(total=total,page_codes=fingerprint(codes),pages=project(rows),
               clock=summary(doc['meta'],rows))
    detail=once(mode+'_detail','/api/v1/funds/'+code)
    require(detail.get('code')==0 and detail['data']['code']==code,'detail')
    stats['detail']=project([detail['data']])
    chart=once(mode+'_chart','/api/v1/funds/'+code+'/chart?days=5')
    points=chart['data']
    require(chart.get('code')==0 and isinstance(points,list) and 0<len(points)<=5,'chart')
    dates=[r['date'] for r in points]
    require(sorted(set(dates))==dates,'chart_order')
    stats['chart_last']=dates[-1]
    stats['chart_count']=len(points)
    stats['chart']=project(points)
    if filtered:
        view=once(mode+'_filtered',root+'&profile=filtered')
        require(view.get('code')==0 and 0<=view['meta']['total']<=total,'filter')
        stats['filtered_total']=view['meta']['total']
    return stats


def memory_highwater(proc):
    info=Path('/proc',str(proc.pid),'status').read_text()
    return {k:int(re.search('^'+k+r':\s+(\d+) kB',info,re.M)[1]) for k in ('VmHWM','VmRSS','VmSwap')}


def pg_stats(env):
    sql="""SELECT json_build_object('pool',count(*),
       'locked',count(*) FILTER (WHERE wait_event_type='Lock'),
       'elsewhere',count(*) FILTER (WHERE datname IS DISTINCT FROM current_database()))
       FROM pg_stat_activity WHERE usename=current_user AND pid<>pg_backend_pid()"""
    p=subprocess.run(['psql','-XAtqw','-v','ON_ERROR_STOP=1'],input=sql.encode(),
        stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,env=env,timeout=3)
    require(p.returncode==0,'pg_sample')
    stats=json.loads(p.stdout)
    require(stats['pool']<=2 and stats['locked']==stats['elsewhere']==0,'pg_activity')
    return stats['pool']


def sample_cgroup():
    try:
        mount=Path('/sys/fs/cgroup')
        cg=Path('/proc/self/cgroup').read_text().strip().split('::')[-1].strip('/')
        target=mount / cg
        if not (target/'memory.events').exists():
            target=mount
        require((target/'memory.swap.max').read_text().strip()=='0' and
                int((target/'memory.max').read_text())==128*1024*1024 and
                int((target/'memory.high').read_text())==96*1024*1024,'cgroup_limit')
        files={f:int((target/f).read_text()) for f in ('memory.current','memory.peak','memory.swap.current')
               if (target/f).is_file()}
        events={key:int(n) for key,n in (line.split() for line in (target/'memory.events').read_text().splitlines())}
        for source,fields in [('cpu.stat',('usage_usec','nr_throttled','throttled_usec')),
                              ('memory.stat',('anon','file','pgmajfault','pgscan','pgsteal'))]:
            values=(target/source).read_text().splitlines()
            files.update({k:int(n) for k,n in (v.split() for v in values) if k in fields})
        for kind in ('memory','cpu','io'):
            path=target/(kind+'.pressure')
            if path.is_file():
                for line in path.read_text().splitlines():
                    if line.startswith('full '):
                        files[kind+'_full_us']=int(line.split('total=')[1])
        return dict(files,high=events['high'],limit=events['max'],oom=events['oom'],oom_kill=events['oom_kill'])
    except (ValueError,OSError,KeyError):
        return None


def _emit(event):
    print(json.dumps(event, sort_keys=True, separators=(',', ':'), allow_nan=False), flush=True)


def _safe_state(proc):
    """Only numeric accounting for this process. Do not inspect any command lines."""
    if proc.poll() is not None:
        return None
    try:
        result=memory_highwater(proc)
        base=Path('/proc',str(proc.pid))
        ticks=(base/'stat').read_text().rsplit(')',1)[1].split()
        result.update(cpu_us=(int(ticks[11])+int(ticks[12]))*1000000//os.sysconf('SC_CLK_TCK'),
                      major_faults=int(ticks[9]))
        return result
    except (OSError, IndexError, ValueError, TypeError):
        return None


def _point(proc, production):
    return dict(at=dt.datetime.now(dt.timezone(dt.timedelta(hours=8))).isoformat(),
                uptime_us=time.monotonic_ns()//1000, usage=usage(), cgroup=sample_cgroup() if production else None,
                process=_safe_state(proc))


def _accepted(entry):
    return bool(entry and 'memory.swap.current' in entry and
                max(entry['memory.swap.current'], entry['high'], entry['limit'],
                    entry['oom'], entry['oom_kill']) == 0)


def exercise(proc, budget_check, env, codes, *, trace=None):
    stats = {}
    end = time.monotonic()+3
    while True:
        require(proc.poll() is None, 'server_exit')
        try:
            with socket.create_connection(('127.0.0.1',PORT),timeout=0.2):
                break
        except ConnectionRefusedError:
            require(time.monotonic()<end,'bind_timeout')
            time.sleep(0.05)
    previous=0.
    latency={}
    resources=[]
    reports={}
    origins=env.get('JKC_PUBLIC_ORIGINS','').split(',')
    pg=[]
    cgroup=[]
    def once(stage, route):
        nonlocal previous
        require(proc.poll() is None,'server_exit')
        wait=previous+1.05-time.monotonic()
        if wait>0:
            time.sleep(wait)
        budget_check()
        production = budget_check is budget
        sink = _emit if production else trace
        number=len(latency)+1
        report={'stage':stage,'number':number}
        if sink is not None:
            point=_point(proc, production)
            if production:
                require(_accepted(point['cgroup']),'memory_pressure')
                require(point['process'] and point['process']['VmSwap']==0,'server_swap')
            sink(dict(point['usage'],shadow_read_stage=stage,number=number,at=point['at'],
                      process=point['process'],cgroup=point['cgroup'],uptime_us=point['uptime_us']))
        previous=time.monotonic()
        checkpoint='transport'
        try:
            result,elapsed=read(route,origin=origins[0] or None,measure=report)
            reports[stage]=report
            latency[stage]=elapsed
            # HTTP status and byte evidence survive even if the post-read gate fails.
            checkpoint='limits'
            budget_check()
            require(elapsed<3300,'latency')
            resources.append(memory_highwater(proc))
            require(resources[-1]['VmSwap']==0,'server_swap')
            if production:
                entry=sample_cgroup()
                require(_accepted(entry),'memory_pressure')
                cgroup.append(entry)
            if stage in ('ready','lof_chart','etf_chart'):
                checkpoint='pool'
                pg.append(pg_stats(env))
            checkpoint='received'
            return result
        except Blocked as failure:
            report['gate']=str(failure)
            raise
        finally:
            if sink is not None:
                # Transport acceptance is separate from the caller's board and cross-page assertions.
                receipt=dict(report,checkpoint=checkpoint,**_point(proc, production))
                sink({'completed_request' if checkpoint=='received' else 'failed_request':receipt})
            elif checkpoint!='received':
                _emit({'failed_request':dict(report,checkpoint=checkpoint)})
    require(once('live','/healthz').get('status')=='alive','health')
    r=once('ready','/readyz')
    require(r.get('status')=='ok' and r.get('market') is True and not r.get('identity')
            and not r.get('modules') and re.fullmatch(r'\d{4}-\d{2}-\d{2}',r['latest_trading_date']),'ready')
    stats['ready_day']=r['latest_trading_date']
    for mode,code in zip(('lof','etf'),codes):
        stats[mode]=board_checks(mode,once,code,filtered=True)
        info=stats[mode]['clock']
        require(info['phase']=='closing' and not any(info[k] for k in
            ('rt','batch','has_source_time','source_times','estimates')),'unexpected_batch')
        stats[mode+'_total']=stats[mode]['total']
    require(len(latency)==12,'budget')
    clock_ticks=os.sysconf('SC_CLK_TCK')
    sched=Path('/proc',str(proc.pid),'stat').read_text().rsplit(')',1)[1].split()
    stats.update(cpu_active_ms=round((int(sched[11])+int(sched[12]))*1000/clock_ticks,2),
                 requests=len(latency),latency_ms=latency,requests_checked=reports,
                 p95_ms=sorted(latency.values())[math.ceil(len(latency)*.95)-1],
                 idle_kib=resources[0]['VmRSS'],last_kib=resources[-1]['VmRSS'],
                 hwm_kib=max(r['VmHWM'] for r in resources),pool_samples=pg,
                 pg_locks=0,server_swap=0)
    if cgroup:
        stats.update(cgroup_max_sample_kib=max(r['memory.current'] for r in cgroup)//1024,
                     cgroup_peak_kib=cgroup[-1].get('memory.peak',0)//1024 or None,
                     cgroup_high=cgroup[-1]['high'], cgroup_hit_limit=cgroup[-1]['limit'],
                     cgroup_oom=cgroup[-1]['oom'],cgroup_oom_kill=cgroup[-1]['oom_kill'],
                     cgroup_swap_bytes=max(r.get('memory.swap.current',0) for r in cgroup))
    return stats


def run(binary, env, budget_check, codes, *, trace=None):
    local_guard(env)
    with socket.socket() as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind(('127.0.0.1',PORT))
    child_env = dict(env, JKC_ROLE='market', JKC_DB_POOL='2', JKC_THREADS='2',
                     JKC_PORT=str(PORT), JKC_DATABASE_URL='dbname='+env['PGDATABASE'])
    server = subprocess.Popen([str(binary)], env=child_env, stdin=subprocess.DEVNULL,
                              stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    stopped = False
    try:
        stats = exercise(server, budget_check, env, codes, trace=trace)
        require(server.poll() is None, 'premature_exit')
    finally:
        if server.poll() is None:
            server.terminate()
        try:
            stopped = server.wait(timeout=4)==0
        except subprocess.TimeoutExpired:
            # This is our own isolated child, never an existing process.
            server.kill()
            server.wait(timeout=3)
    require(stopped,'shutdown')
    require(server.returncode == 0,'exit')
    budget_check()
    stats['readonly_socket'] = True
    stats['timeout_caps_ms'] = [1800,120,4000]
    stats['stopped'] = True
    return stats


def usage():
    raw = {k:int(n) for k,n in (l.split() for l in Path('/proc/vmstat').read_text().splitlines())
           if k in ('pswpin','pswpout','oom_kill')}
    raw['free_mib'] = int(re.search(r'^MemAvailable:\s+(\d+) kB',Path('/proc/meminfo').read_text(),re.M)[1])//1024
    for line in Path('/proc/pressure/memory').read_text().splitlines():
        name,*fields=line.split()
        parts=dict(i.split('=') for i in fields)
        raw['psi_'+name]=[float(parts['avg10']),int(parts['total'])]
    raw['stall']=sum(int(n) for k,n in (l.split() for l in Path('/proc/vmstat').read_text().splitlines())
                     if k.startswith('allocstall_'))
    return raw


def budget():
    v=usage()
    require(0<=v['pswpin']-int(os.environ['JKC_PROBE_IN'])<=512,'paging_in')
    require(0<=v['pswpout']-int(os.environ['JKC_PROBE_OUT'])<=128,'paging_out')
    require(v['stall']==int(os.environ['JKC_PROBE_STALL']),'stall')
    require(0<=v['psi_full'][1]-int(os.environ['JKC_PROBE_FULL'])<=100000,'pressure_total')
    require(v['oom_kill']==int(os.environ['JKC_PROBE_OOM']),'oom')
    require(v['psi_full'][0]<=0.30,'pressure')
    require(v['free_mib']>=512 and os.getloadavg()[0]<1.7,'resource')
    return v['free_mib']


def main():
    resource.setrlimit(resource.RLIMIT_CORE,(0,0))
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(2))
    require(os.geteuid()!=0 and pwd.getpwuid(os.geteuid()).pw_name==ROLE, 'service_user')
    require([s.split(':')[0].strip() for s in Path('/proc/net/dev').read_text().splitlines()[2:]]==['lo'], 'private_network')
    require(budget()>=512, 'entry_memory')
    name = os.environ['PGDATABASE']
    require(re.fullmatch('[A-Za-z0-9_][A-Za-z0-9_-]{0,62}',name), 'database')
    binary = Path('/run/jkc-b1-shadow/jkc_server')
    validate_elf(binary, os.environ['JKC_EXPECTED_SHA256'])
    env = dict(PATH='/usr/bin:/bin',LANG='C.UTF-8',PGHOST='/run/postgresql',
               PGUSER=ROLE,PGDATABASE=name,PGPORT='5432',PGAPPNAME='jkc_b1_shadow',
               PGOPTIONS=PG_FLAGS,PGCONNECT_TIMEOUT='2')
    required=os.environ.get('JKC_MARKET_REQUIRE_CALENDAR','0')
    require(required in ('0','1'),'calendar_mode')
    env['JKC_MARKET_REQUIRE_CALENDAR']=required
    origins=os.environ.get('JKC_PUBLIC_ORIGINS','').split(',')
    require(1<=len(origins)<=8 and len(origins)==len(set(origins)) and
            all(re.fullmatch(r'https://[a-z0-9.-]+',v) for v in origins),'origins')
    env['JKC_PUBLIC_ORIGINS']=','.join(origins)
    samples=os.environ.get('JKC_PROBE_CODES','').split(',')
    require(len(samples)==2 and all(re.fullmatch('[15][0-9]{5}',v) for v in samples),'sample_pair')
    stats=run(binary,env,budget,samples)
    print(json.dumps(stats,sort_keys=True))


if __name__=='__main__':
    try:
        main()
    except Blocked as e:
        print(json.dumps({'ok':False, 'gate':str(e)}))
        sys.exit(2)
    except Exception:
        print('{"ok":false,"gate":"probe_failed"}')
        sys.exit(2)
