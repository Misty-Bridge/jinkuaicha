use super::*;
use axum::{
    body::{to_bytes, Body},
    http::Request,
};
use std::{cell::RefCell, time::Instant};
use tower::ServiceExt;

thread_local! {
    pub(super) static PROFILE: RefCell<(String,u128,u128)> = RefCell::default();
}
pub(super) fn record(sql: &str, db: u128, rows: u128) {
    PROFILE.with_borrow_mut(|r| *r = (sql.to_owned(), db, rows));
}

async fn explain(pool: &PgPool) {
    let query = PROFILE.with_borrow(|r| r.0.clone());
    let (name,generic,custom)=sqlx::query_as::<_,(String,i64,i64)>("SELECT name::text,generic_plans,custom_plans FROM pg_prepared_statements WHERE statement=$1")
        .bind(query).fetch_one(pool).await.unwrap();
    assert!(name.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_'));
    println!("prepared generic={generic} custom={custom}");
    let sql = format!(
        r#"EXECUTE "{name}"(NULL,NULL,NULL,NULL,NULL,NULL,'LOF',NULL,'{{}}',NULL,50,0,NULL)"#
    );
    let plan =
        sqlx::query_scalar::<_, Value>(&format!("EXPLAIN (ANALYZE,BUFFERS,FORMAT JSON) {sql}"))
            .fetch_one(pool)
            .await
            .unwrap();
    let root = &plan[0];
    println!(
        "plan={} exec={} JIT={} shared={} local={}",
        root["Planning Time"],
        root["Execution Time"],
        root["JIT"]["Timing"]["Total"],
        root["Plan"]["Shared Hit Blocks"],
        root["Plan"]["Local Hit Blocks"]
    );
    fn summary(p: &Value) {
        let t = p["Actual Total Time"].as_f64().unwrap_or_default();
        let n = p["Actual Loops"].as_f64().unwrap_or_default();
        if t * n > 0.5 || n > 100. {
            println!(
                "{} {} {} rows={} loops={} ms={:.2} cost={}",
                p["Node Type"],
                p["Relation Name"],
                p["Alias"],
                p["Actual Rows"],
                n,
                t * n,
                p["Total Cost"]
            );
        }
        if let Some(ps) = p["Plans"].as_array() {
            for child in ps {
                summary(child)
            }
        }
    }
    summary(&root["Plan"]);
}
#[tokio::test(flavor = "current_thread")]
#[ignore = "local synthetic market DB only"]
async fn routing() {
    let n = std::env::var("MARKET_SAMPLE_SIZE")
        .unwrap_or_else(|_| "2200".into())
        .parse::<u32>()
        .unwrap();
    assert!((200..=4000).contains(&n));
    let pool = sqlx::postgres::PgPoolOptions::new()
        .max_connections(1)
        .connect("postgresql://postgres@127.0.0.1:55432/jkc_market?sslmode=disable")
        .await
        .unwrap();
    sqlx::raw_sql("BEGIN; CREATE SCHEMA market_perf; SET LOCAL search_path=market_perf;")
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&pool)
        .await
        .unwrap();
    let seed = r#"insert into fund_info(code,name,fund_type,market) values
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
"#;
    sqlx::raw_sql(seed).execute(&pool).await.unwrap();
    sqlx::raw_sql(&format!("INSERT INTO fund_info(code,name,fund_type,market)
        SELECT lpad(i::text,6,'0'),'样本'||i,'指数','SH' FROM generate_series(108,{n})i;
        INSERT INTO fund_daily(code,trade_date,close,nav,nav_date,premium_rate,volume,amount,turnover_rate)
        SELECT code,'2026-01-05',1,1,'2026-01-05',0,100,10000,2 FROM fund_info WHERE code>'000107';
        INSERT INTO fund_category SELECT code,'LOF' FROM fund_info WHERE code>'000107';
        REFRESH MATERIALIZED VIEW fund_snapshot;
        ANALYZE fund_info; ANALYZE fund_daily; ANALYZE fund_snapshot; ANALYZE fund_category;
        ANALYZE fund_fee; ANALYZE fund_holdings; ANALYZE trade_calendar; ANALYZE fund_asset_map; ANALYZE asset_master;
        ANALYZE fund_est_nav; ANALYZE fund_est_evidence;")).execute(&pool).await.unwrap();
    let app = router(Some(pool.clone()));
    let base = "/api/v1/funds?filter_mode=lof&size=50&sort=premium_rate&order=desc&page=";
    let urls = [
        format!("{base}1"),
        format!("{base}2"),
        format!("{base}1&search={n:06}"),
        "/api/v1/funds/000001".into(),
        "/api/v1/funds/query".into(),
    ];
    let post =
        json!({"codes":(1..=180).map(|i|format!("{i:06}")).collect::<Vec<_>>(),"page":1,"size":50})
            .to_string();
    let mut lat = vec![Vec::new(); 5];
    let mut expected = vec![None; 5];
    for pass in -3..30 {
        for (i, url) in urls.iter().enumerate() {
            let req = if i == 4 {
                Request::post(url)
                    .header("content-type", "application/json")
                    .body(Body::from(post.clone()))
                    .unwrap()
            } else {
                Request::get(url).body(Body::empty()).unwrap()
            };
            let start = Instant::now();
            let resp = app.clone().oneshot(req).await.unwrap();
            assert_eq!(resp.status(), 200);
            let body = to_bytes(resp.into_body(), 1 << 20).await.unwrap();
            let wall = start.elapsed().as_micros();
            let (db, rows) = PROFILE.with_borrow(|r| (r.1, r.2));
            let mut item: Value = serde_json::from_slice(&body).unwrap();
            if i != 3 {
                item["meta"]["data_timestamp"] = Value::Null;
            }
            if i < 2 {
                assert_eq!(item["meta"]["total"], n - 2);
                assert_eq!(item["data"].as_array().unwrap().len(), 50);
            }
            if i == 2 {
                assert_eq!(item["data"][0]["code"], format!("{n:06}"))
            }
            if pass == -3 {
                use std::hash::{DefaultHasher, Hash, Hasher};
                let mut h = DefaultHasher::new();
                item.hash(&mut h);
                println!("sample {i} signature {:016x}", h.finish());
            }
            assert_eq!(expected[i].get_or_insert_with(|| item.clone()), &item);
            if pass >= 0 {
                lat[i].push([wall, db, rows, wall - db - rows]);
            }
            if pass == 29 && i == 0 {
                explain(&pool).await
            }
        }
    }
    for (i, mut obs) in lat.into_iter().enumerate() {
        print!("case {i} us wall,db+decode,normalize,rest:");
        for j in 0..4 {
            obs.sort_by_key(|v| v[j]);
            print!(" {}/{}", obs[14][j], obs[28][j]);
        }
        println!();
    }
    sqlx::raw_sql("ROLLBACK").execute(&pool).await.unwrap();
}
