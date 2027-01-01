import os,sys,time,json,http.client,concurrent.futures as cf
from pathlib import Path
root=Path(os.environ['JKC_BACKEND'])
sys.path.insert(0,str(root/'tests'))
from isolation import Sandbox
class PG(Sandbox):
 def start_redis(self):pass
assert sys.flags.isolated and __debug__ and [x.split(':')[0].strip() for x in Path('/proc/net/dev').read_text().splitlines() if ':' in x]==['lo']
server=Path(os.environ['CHART'])
url='/api/v1/funds/199991/chart?days='
def get(path='/ready',headers=None,expect=200):
 h=http.client.HTTPConnection('127.0.0.1',18192,timeout=3)
 try:
  h.request('GET',path,headers=headers or {})
  r=h.getresponse();data=r.read()
  assert r.status==expect,(path,r.status)
  if expect!=200:return
  assert r.getheader('Cache-Control')=='no-store' and r.getheader('Vary')=='Origin'
  if headers:assert r.getheader('Access-Control-Allow-Origin')==headers['Origin']
  return json.loads(data)
 finally:h.close()
with PG() as b:
 q=b.sql
 q((root/'storage/schema.sql').read_text())
 q('REVOKE CREATE ON SCHEMA public FROM PUBLIC;')
 q(Path('grant.sql').read_text())
 env={k:v for k,v in b.env.items() if k not in ('PGUSER','PGOPTIONS','PGPASSFILE','PGPASSWORD')}
 q("""INSERT INTO fund_daily(code,trade_date,close,nav_date,nav,volume,amount,turnover_rate,data_source)
 SELECT '199991','2025-01-01'::date+n,1+n%7*0.01,'2025-01-01'::date+n,1,100,10000,2,'tencent_kline' FROM generate_series(0,399) n;
 UPDATE fund_daily SET data_source='qfq' WHERE trade_date='2026-02-03';
 UPDATE fund_daily SET nav_date='2026-02-01' WHERE trade_date='2026-02-02';
 UPDATE fund_daily SET volume=0 WHERE trade_date='2026-02-01';
 INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,snapshot_time)
 SELECT '199991','2026-02-04',1,1.0234,ts::timestamptz FROM unnest(array['2026-02-04 09:32+08','2026-02-04 15:07+08']) ts;
 INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,snapshot_time) VALUES('199991','2026-02-04',2,2.1,'2026-02-04 15:08+08');""")
 sql=Path('query.inc').read_text().split('R"CHART(')[1].split(')CHART"')[0]
 q('PREPARE chart(text,int) AS '+sql+";EXECUTE chart('199991',7);",user='jkc_chart_reader')
 p=b.child([server],'service.log',env)
 try:
  b.ready(p,lambda:get()['ready'],'service.log')
  for days in [7,30,90,180,365]:
   data=get(url+str(days))['data']
   assert len(data)==days and data[-1]['date']=='2026-02-04'
   assert data[-1]['est_nav_error']==2.34 and data[-1]['est_nav_time']=='2026-02-04T07:07:00+00:00'
   assert data[-2]['price']==data[-2]['volume']==data[-3]['est_nav_realized']==data[-4]['price']==None
   assert data[-1]['avg_premium_3d']==get(url+'7')['data'][-1]['avg_premium_3d']
  print('PASS five windows, UTC estimates, adjusted, no volume, previous NAV, rolling history')
  for o in ['https://jinkuaicha.com','https://www.jinkuaicha.com']:get(url+'30',{'Origin':o})
  for h in [{'Origin':'null'},{'Authorization':'synthetic'},{'Cookie':'test'}]:get(url+'7',h,503)
  for v in ['1','07','30&days=7','7&x=1']:get(url+v,expect=503)
  print('PASS CORS, auth and raw query guard')
  for grant in ['UPDATE(amount) ON fund_daily','SELECT(open) ON fund_daily','CREATE ON SCHEMA public']:
   q('GRANT '+grant+' TO jkc_chart_reader')
   get(url+'30',expect=503)
   q('REVOKE '+grant+' FROM jkc_chart_reader')
   get(url+'30')
  q('REVOKE SELECT(nav) ON fund_est_nav FROM jkc_chart_reader')
  get('/ready',expect=503)
  q('GRANT SELECT(nav) ON fund_est_nav TO jkc_chart_reader')
  get('/ready')
  print('PASS privilege drift, revoke, restore')
  def measure(i):
   t=time.monotonic();get(url+str([7,30,90,180,365][i%5]));return round((time.monotonic()-t)*1000,2)
  for n in [1,2,4]:
   with cf.ThreadPoolExecutor(n) as ex:
    t=sorted(ex.map(measure,range(40)))
    print(n,len(t),t[19],t[37],t[-1], 'concurrency n p50 p95 max ms')
  print(next(l for l in Path(f'/proc/{p.pid}/status').read_text().splitlines() if l.startswith('VmHWM')))
 finally:p.terminate();p.wait(3)
