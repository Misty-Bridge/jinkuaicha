//! In-process loopback HTTP server. Vendor::read refuses non-loopback in test builds.
use super::*;
use crate::vendor::{Fault, Vendor};
use axum::{
    http::{HeaderMap, StatusCode, Uri},
    response::IntoResponse,
    Router,
};
use std::sync::{
    atomic::{AtomicUsize, Ordering},
    Arc,
};

fn market(symbol: &str, stamp: &str, change: &str) -> String {
    let mut f = vec![""; 39];
    for (i, v) in [
        (1, "模拟"),
        (2, &symbol[2..]),
        (3, "1.1"),
        (4, "1"),
        (6, "100"),
        (30, stamp),
        (32, change),
        (37, "1.1"),
        (38, "2"),
    ] {
        f[i] = v
    }
    format!("v_{symbol}=\"{}\";", f.join("~"))
}
pub(crate) async fn server() -> (Vendor, Arc<AtomicUsize>, tokio::task::JoinHandle<()>) {
    let hits = Arc::new(AtomicUsize::new(0));
    let count = hits.clone();
    let app=Router::new().fallback(move|uri:Uri,headers:HeaderMap|{
        let request=count.fetch_add(1,Ordering::SeqCst);
        async move {
            let target=uri.path_and_query().unwrap().as_str();
            let body=match target{
                "/q=sh599991"=>return encoding_rs::GBK.encode(&market("sh599991","20260612150000","10")).0.into_owned().into_response(),
                "/q=sh600001"=>return encoding_rs::GBK.encode(&market("sh600001","20260612100000","5")).0.into_owned().into_response(),
                "/q=sh599992"=>return StatusCode::TOO_MANY_REQUESTS.into_response(),
                "/q=sh599993"=>return vec![0u8;1024*1024+1].into_response(),
                "/f10/lsjz?fundCode=599991&pageIndex=1&pageSize=5" if headers.get("referer").is_some()=>r#"{"ErrCode":0,"Data":{"LSJZList":[{"FSRQ":"2026-06-12","DWJZ":"1.0","SHZT":"开放赎回","SGZT":"开放申购"}]}}"#,
                "/appstock/app/fqkline/get?param=sh599991,day,,,10,qfq"=>r#"{"code":0,"data":{"sh599991":{"qfqday":[["2026-06-12","1","1.1","1.2","1","100"]]}}}"#,
                "/jbgk_599991.html"=>"<table><tr><th>基金全称</th><td>模拟基金<th>基金类型</th><td>ETF</td></tr><tr><th>净资产规模</th><td>25000万元</td></tr></table>",
                "/jjfl_599991.html"=>"申购费率<table><tr><td><strike>1.5%</strike>0.15%</td></tr></table>赎回费率<table><tr><td>0.5%</td></tr></table><table><tr><td>日累计申购限额</td><td>20万元</td></tr></table>",
                "/FundArchivesDatas.aspx?type=jjcc&code=599991&topline=10"=>r#"var apidata={content:"2026年1季度股票投资明细<span>截止至：2026-03-31</span><table><tr><td>1</td><td>600001</td><td>样本持仓</td><td></td><td></td><td></td><td>10%</td><td>1,200</td></tr></table><table><tr><td>不要读取</td></tr></table>",arryear:[2026]}"#,
                "/q=sh599994" if request==0=>return StatusCode::SERVICE_UNAVAILABLE.into_response(),
                "/q=sh599995,sh599996"=>return encoding_rs::GBK.encode(&market("sh599995","20260612100000","5")).0.into_owned().into_response(),
                _ if target.starts_with("/q=sh51") || target=="/q=sh599994"=>{
                    let rows=target[3..].split(',').map(|s|market(s,"20260612100000","5")).collect::<String>();
                    return encoding_rs::GBK.encode(&rows).0.into_owned().into_response()
                }
                _=>return StatusCode::NOT_FOUND.into_response()
            };
            body.into_response()
        }
    });
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let mut vendor = Vendor::new(3).unwrap();
    vendor.mock = format!("http://{}", listener.local_addr().unwrap());
    let handle = tokio::spawn(async move { axum::serve(listener, app).await.unwrap() });
    (vendor, hits, handle)
}
#[tokio::test]
async fn response_limits_and_cooldown() {
    let (v, hits, task) = server().await;
    assert_eq!(
        v.quotes(&["sh599993".into()]).await.unwrap_err(),
        Fault::Invalid
    );
    assert_eq!(
        v.quotes(&["sh599992".into()]).await.unwrap_err(),
        Fault::Blocked
    );
    assert_eq!(
        v.quotes(&["sh599991".into()]).await.unwrap_err(),
        Fault::Blocked
    );
    assert_eq!(hits.load(Ordering::SeqCst), 2);
    task.abort()
}
#[tokio::test]
async fn http_decoding_and_staleness() {
    let (v, _, task) = server().await;
    let at = "2026-06-12T20:30:00".parse().unwrap();
    let codes = vec!["599991".to_string()];
    let f = v.fetch(Job::Quote, &codes, at).await.unwrap();
    assert!(f.quotes[0].contains("模拟"));
    assert!(vendor::validate_fresh(&f, Job::Quote, &codes).is_ok());
    let stale = v
        .fetch(Job::Nav, &codes, "2026-07-03T12:00:00".parse().unwrap())
        .await
        .unwrap();
    assert_eq!(
        vendor::validate_fresh(&stale, Job::Nav, &codes),
        Err(Fault::Stale)
    );
    assert!(v
        .fetch(Job::Bar, &codes, "2026-06-15T20:30:00".parse().unwrap())
        .await
        .is_err());
    task.abort()
}

#[tokio::test]
#[ignore = "requires isolated local PostgreSQL"]
async fn http_to_postgres() {
    let base = store::connect().await.unwrap();
    let schema = format!("scratch_{}", chrono::Utc::now().timestamp_micros());
    sqlx::query(&format!("CREATE SCHEMA {schema}"))
        .execute(&base)
        .await
        .unwrap();
    let options = (*base.connect_options())
        .clone()
        .options([("search_path", schema.as_str())]);
    let pool = sqlx::postgres::PgPoolOptions::new()
        .max_connections(2)
        .connect_with(options)
        .await
        .unwrap();
    store::init(&pool).await.unwrap();
    sqlx::query("INSERT INTO trade_calendar VALUES ('2026-06-06',false),('2026-06-15',true)")
        .execute(&pool)
        .await
        .unwrap();
    let (client, hits, task) = server().await;
    let codes = vec!["599991".to_string()];
    let stages = [
        ("2026-06-06T08:00:00", vec![Job::Holdings], false),
        ("2026-06-12T09:00:00", vec![Job::Info, Job::Fee], true),
        ("2026-06-12T20:30:00", vec![Job::Quote, Job::Bar], true),
        ("2026-06-12T22:00:00", vec![Job::Nav], true),
    ];
    for (time, jobs, open) in stages {
        let at = time.parse().unwrap();
        for _ in 0..2 {
            remote::tasks(&pool, &client, &codes, &jobs, at, at, open)
                .await
                .unwrap();
        }
    }
    assert_eq!(hits.load(Ordering::SeqCst), 6);
    let archive: Vec<Frame> = serde_json::from_str(include_str!("../synthetic.json")).unwrap();
    store::run(&pool, archive.into_iter().last().unwrap())
        .await
        .unwrap();
    let at = "2026-06-12T10:00:00".parse().unwrap();
    remote::tasks(&pool, &client, &codes, &[Job::Estimate], at, at, true)
        .await
        .unwrap();
    let actual: (f64, f64, f64, f64, String, f64) = sqlx::query_as(
        "SELECT i.aum::float8,f.purchase_fee_rate::float8,f.purchase_limit::float8,
        (h.holdings->0->>'shares')::float8,s.suspension_status,e.est_nav::float8
        FROM fund_info i JOIN fund_fee f USING(code) JOIN fund_holdings h USING(code)
        JOIN fund_snapshot s USING(code) JOIN fund_est_verified e USING(code)",
    )
    .fetch_one(&pool)
    .await
    .unwrap();
    assert_eq!(actual, (2.5, 1.5, 200000., 1200., "trading".into(), 1.005));
    let stale = "2026-06-15T20:30:00".parse().unwrap();
    assert!(
        remote::tasks(&pool, &client, &codes, &[Job::Bar], stale, stale, true)
            .await
            .is_err()
    );
    let status: String = sqlx::query_scalar("SELECT status FROM ingest_health WHERE job='day'")
        .fetch_one(&pool)
        .await
        .unwrap();
    assert_eq!(status, "stale");
    task.abort();
    pool.close().await;
    sqlx::query(&format!("DROP SCHEMA {schema} CASCADE"))
        .execute(&base)
        .await
        .unwrap();
    base.close().await;
}
#[test]
fn suspension_and_invalid_responses() {
    let at = "2026-06-12T15:00:00".parse().unwrap();
    let no_volume = market("sh599991", "20260612150000", "0").replace("~100~", "~0~");
    assert_eq!(
        quote(&no_volume, at).unwrap().data["suspension_status"],
        "suspended"
    );
    for job in [Job::Info, Job::Fee, Job::Holdings] {
        assert_eq!(
            profiles::parse(job, "<html>missing</html>", at.date()),
            Err(Fault::Invalid)
        );
    }
}

#[test]
fn require_explicit_date_before_first_holdings_table() {
    let day = "2026-07-01".parse().unwrap();
    let parse = |header: &str| {
        profiles::parse(
            Job::Holdings,
            &format!(
                r#"var apidata={{content:"{header}<table><tr><td>1</td><td>600001</td><td>模拟</td><td></td><td></td><td></td><td>10%</td></tr></table>截止至：2026-06-30",arryear:[2026]}}"#
            ),
            day,
        )
    };
    for header in [
        "2026年2季度股票投资明细",
        "2026年2季度 截止至：2026-06-01",
        "2026年2季度 截止至：2026-03-31",
        "2026年2季度 截止至：2026-06-30 报告日期：2026-06-01",
        "截止至：2026-06-30",
        "2026年2季度 公告日：2026-06-30",
        "2026年2季度 2026年1季度 截止至：2026-06-30",
        "2026年1季度 截止至：2026-03-01",
        "2025年4季度",
        "2025年3季度 截止至：2025-09-01",
    ] {
        assert!(parse(header).is_err(), "{header}");
    }
    assert_eq!(
        parse("2026年2季度 股票投资明细 截止至：2026-06-30").unwrap()["report_date"],
        "2026-06-30"
    );
    assert_eq!(
        parse("2026年1季度 截止至：2026年03月31日").unwrap()["report_date"],
        "2026-03-31"
    );
    assert_eq!(
        parse("2025年4季度 报告期末：2025-12-31").unwrap()["report_date"],
        "2025-12-31"
    );
    assert_eq!(
        parse("2026年3季度 截止至：2026-09-30").unwrap_err(),
        Fault::Stale
    );
}
