insert into fund_info(code,name,fund_type,market) values
 ('000001','甲合成','指数','SH'),('000002','乙合成','指数','SZ'),('000003','丙合成','指数','SZ');
insert into fund_category values ('000001','LOF'),('000001','ETF'),('000002','LOF'),('000003','ETF');
insert into trade_calendar values ('2026-01-05',true);
insert into fund_daily(code,trade_date,close,nav,nav_date,premium_rate,volume,amount,turnover_rate) values
 ('000001','2025-12-30',1.9,1,'2025-12-30',90,100,19000,2),
 ('000001','2025-12-31',0.98,1,'2025-12-31',-2,100,9800,2),
 ('000001','2026-01-02',1,null,null,null,100,10000,2),
 ('000001','2026-01-05',1.1,1,'2026-01-02',10,100,11000,2),
 ('000002','2026-01-05',1.1,null,null,null,100,11000,2),
 ('000003','2026-01-05',0.9,1,'2026-01-05',-10,100,9000,2);
insert into fund_est_nav(code,trade_date,snapshot_time,est_nav,est_change_pct,nav) values
 ('000001','2026-01-05','2026-01-05 10:00+08',1.01,1,1),
 ('000001','2026-01-05','2026-01-05 15:10+08',1.05,5,1),
 ('000001','2026-01-05','2026-01-05 15:11+08',1.06,6,1);
refresh materialized view fund_snapshot;
insert into fund_info(code,name,fund_type,market)
select lpad(i::text,6,'0'),'批次'||i,'指数','SH' from generate_series(4,107)i;
insert into fund_daily(code,trade_date,close,nav,nav_date,premium_rate,volume,amount,turnover_rate)
select code,'2026-01-05',1,1,'2026-01-05',0,100,10000,2 from fund_info where code>'000003';
insert into fund_category select code,'LOF' from fund_info where code>'000003';
update fund_daily set updated_at='2026-01-05 15:11+08',created_at='2026-01-05 15:11+08';
refresh materialized view fund_snapshot;
insert into fund_holdings(code,quarter,report_date,holdings)
values ('000001','2025Q4','2025-12-31','[{"code":"699991","pct":40}]');
insert into asset_master(code,name,asset_type,market) values ('699991','成分样本','stock','SH');
insert into fund_asset_map(fund_code,asset_code,report_date,weight)
values ('000001','699991','2025-12-31',40);
insert into asset_daily(code,trade_date,close) values ('699991','2026-01-05',12.34);
-- Evidence for synthetic fund slices only. The raw Jan 2 row is intentionally unverified.
insert into fund_est_evidence(code,trade_date,snapshot_time,source,quarter,report_date,holdings,revision,inputs,slice)
select a.code,a.trade_date,a.snapshot_time,'official_statement',h.quarter,h.report_date,h.holdings,
       1,jsonb_build_object(
         'model','jkc_market.estimate.v1','base',a.nav,'nav_date','2026-01-02',
         'weights',jsonb_build_array(jsonb_build_array('sh699991',40)),
         'pairs',jsonb_build_array(jsonb_build_array(40,a.est_change_pct*2.5)),
         'index',null,'index_change',null,
         'observed_beijing',jsonb_build_object('sh699991',a.snapshot_time AT TIME ZONE 'Asia/Shanghai')
       ),to_jsonb(a)
from fund_est_nav a join fund_holdings h using(code) where a.code='000001';
insert into fund_est_nav(code,trade_date,snapshot_time,est_nav,est_change_pct,nav)
values ('000001','2026-01-02','2026-01-02 15:09:59+08',1.07,7,1);
