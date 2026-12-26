import {PGlite} from './.bench/node_modules/@electric-sql/pglite/dist/index.js';
import {readFileSync} from 'node:fs';

import assert from 'node:assert/strict';
const file=(name:string)=>readFileSync(new URL('../'+name+'.sql',import.meta.url),'utf8');
const db=new PGlite();
try {
 await db.exec(file('schema'));
 // Pinned CPython round(x,n), PostgreSQL numeric, JS Math.round and toFixed.
 for(const [x,n,py,pg,js,fixed] of [
   [2.5,0,2,3,3,3],[0.5,0,0,1,1,1],[-2.5,0,-2,-3,-2,-3],
   [0.125,2,0.12,0.13,0.13,0.13],[2.675,2,2.67,2.68,2.68,2.67]
 ]){
   const value=(await db.query('SELECT round($1::numeric,$2::int)::float8 v',[String(x),n])).rows[0].v;
   assert.deepEqual([value,Math.round(x*10**n)/10**n,Number(x.toFixed(n))],[pg,js,fixed]);
   // Round the exact binary64 fraction half-even, using the CPython golden values.
   const bits=new DataView(new ArrayBuffer(8));
   bits.setFloat64(0,Math.abs(x));
   const raw=bits.getBigUint64(0);
   const scale=1n << (1075n-(raw>>52n));
   const mantissa=((raw&((1n<<52n)-1n))|(1n<<52n))*10n**BigInt(n);
   const q=mantissa/scale, r=mantissa%scale;
   const inc=2n*r>scale || (2n*r===scale && q%2n===1n);
   assert.equal(Math.sign(x)*Number(q+BigInt(inc))/10**n,py);
 }
 await db.exec(`
 INSERT INTO fund_info(code,name,market) SELECT lpad(i::text,6,'0'),'样本'||i,'SH' FROM generate_series(1,411) i;
 INSERT INTO fund_category SELECT code,'LOF' FROM fund_info;
 INSERT INTO fund_category VALUES ('000001','ETF');
 INSERT INTO fund_daily(code,trade_date,close,nav,nav_date,premium_rate,amount)
 SELECT code,date '2026-01-05'-i,1.1,1,CASE WHEN i>0 THEN date '2026-01-05'-i END,
 CASE WHEN i!=1 THEN i END,100 FROM fund_info CROSS JOIN generate_series(0,249) i;
 INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,snapshot_time) VALUES
 ('000001','2026-01-05',1,1.02,'2026-01-05 17:20+08'),
 ('000001','2026-01-05',1,1.03,'2026-01-05 18:20+08'),
 ('000001','2026-01-04',1,1.02,'2026-01-04 15:10+08'),
 ('000001','2026-01-04',1,1.03,'2026-01-04 15:10:01+08');
 REFRESH MATERIALIZED VIEW fund_snapshot; ANALYZE fund_daily;
 `);
 const sql=file('src/list').replace('/*membership*/','s.code IN (SELECT fc.code FROM fund_category fc WHERE fc.category=$7)').replace('/*overlay*/',"LEFT JOIN jsonb_to_recordset($14::jsonb) rt(code text,price numeric,est_nav numeric,suspended boolean) ON rt.code=s.code").replaceAll('/*sort*/','amount DESC');
 const args:unknown[]=[null,null,null,null,null,null,'LOF',null,[],null,100,0,null,'[]'];
 const rows=async(q:string=sql,params:unknown[]=args)=>(await db.query<{total:number,kpi:{flat_count:number}, item:{code:string,nav_date:string,rates:number[],holdings:unknown[]}}>(q,params)).rows;
 const data=[];for(let i=0;i<411;i+=100){let p=args.slice();p[11]=i;data.push(...await rows(sql,p));}
 assert.equal(data.length,411);
 assert.equal(data[0].total,411);
 const baseline=await rows(`WITH ranked AS (SELECT code,trade_date,premium_rate,row_number() over(partition by code order by trade_date desc) rn FROM fund_daily),
 dates AS (SELECT DISTINCT ON(code) code,nav_date FROM fund_daily WHERE nav_date IS NOT NULL ORDER BY code,trade_date DESC)
 SELECT code,nav_date::text,jsonb_agg(premium_rate ORDER BY trade_date DESC) rates FROM ranked JOIN dates USING(code) WHERE rn<=3 GROUP BY code,nav_date ORDER BY code`,[]);
 assert.deepEqual(data.map(({item:{code,nav_date,rates}})=>({code,nav_date,rates})),baseline);
 let a=args.slice();a[11]=500;
 assert.deepEqual(await rows(sql,a),[{total:411,kpi:data[0].kpi,item:null}]);assert.equal(data.at(-1).kpi.flat_count,411);
 a=args.slice();a[8]=['000001'];a[9]=110;
 assert.equal((await rows(sql,a))[0].total,1);
 a=args.slice();a[6]='ETF';a[7]='000001';
 assert.deepEqual((await rows(sql.replace('/*detail*/',file('src/detail')),a))[0].item.holdings,[]);
 const chart=(await db.query<Record<string,{est_nav:number}>>(file('src/chart'),['000001',2])).rows;
 for(const row of chart)assert.equal(Object.values(row)[0].est_nav,null);
 const times=[];
 for(let i=0;i<7;i++){let t=performance.now();await rows();times.push(Math.round(performance.now()-t));}
 console.log('PGlite 411 x 250, 100 results + global KPI, comparison passed, ms:',times,'median',times.sort((a,b)=>a-b)[3]);
} catch(e){console.error(e instanceof Error?e.message:'benchmark failed');process.exitCode=1} finally {await db.close()}
