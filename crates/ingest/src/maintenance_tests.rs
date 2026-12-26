use super::*;
use crate::{estimate, mock, remote, vendor::Fault};

fn sample() -> Input {
    serde_json::from_str(include_str!("../batch.sample.json")).unwrap()
}
#[test]
fn classification_and_input_boundaries() {
    let mut b = sample();
    b.check().unwrap();
    assert_eq!(classify(&b.listings[0]).unwrap(), "LOF");
    assert_eq!(classify(&b.listings[1]).unwrap(), "ETF");
    for (code, name, expected) in [
        ("000001", "样本ETF", None),
        ("511999", "货币ETF", None),
        ("508999", "样本", Some("REITs")),
        ("163999", "样本", Some("LOF")),
        ("159999", "自由现金流ETF", Some("ETF")),
        ("588999", "样本", Some("ETF")),
        ("159999", "现金", None),
    ] {
        let l = Listing {
            code: code.into(),
            name: name.into(),
            category: None,
            fund_type: None,
        };
        assert_eq!(classify(&l).ok(), expected);
    }
    b.calendar[3].is_trading = true;
    assert!(b.check().is_err());
    let mut gap = sample();
    gap.calendar.remove(1);
    assert!(gap.check().is_err());
    let mut invalid = sample();
    invalid.history[0].nav_date = Some(invalid.as_of);
    assert!(invalid.check().is_err());
}

#[tokio::test]
#[ignore = "requires isolated local PostgreSQL"]
async fn isolated_maintenance() {
    let base = store::single_connection().await.unwrap();
    let schema = format!("maintenance_{}", chrono::Utc::now().timestamp_micros());
    sqlx::query(&format!("CREATE SCHEMA {schema}"))
        .execute(&base)
        .await
        .unwrap();
    let options = (*base.connect_options())
        .clone()
        .options([("search_path", schema.as_str())]);
    let pool = sqlx::postgres::PgPoolOptions::new()
        .max_connections(1)
        .connect_with(options)
        .await
        .unwrap();
    store::init(&pool).await.unwrap();
    let mut invalid = sample();
    invalid.history[0].trade_date = "2026-06-13".parse().unwrap();
    invalid.as_of = "2026-06-14".parse().unwrap();
    assert!(apply(&pool, &invalid).await.is_err());
    let n: i64 = sqlx::query_scalar("SELECT count(*) FROM fund_info WHERE code='501997'")
        .fetch_one(&pool)
        .await
        .unwrap();
    assert_eq!(n, 0);
    assert!(apply(&pool, &sample()).await.unwrap() > 0);
    assert_eq!(apply(&pool, &sample()).await.unwrap(), 0);
    let row:(String,f64,f64)=sqlx::query_as("SELECT category,change_pct::float8,premium_rate::float8 FROM fund_snapshot WHERE code='501997'").fetch_one(&pool).await.unwrap();
    assert_eq!(row, ("LOF".into(), 10., 10.));
    let mut conflict = sample();
    conflict.history[1].close = 1.05;
    assert!(apply(&pool, &conflict).await.is_err());
    let mut calendar = sample();
    calendar.calendar[1].is_trading = false;
    assert!(apply(&pool, &calendar).await.is_err());
    let (v, hits, server) = mock::server().await;
    let at = "2026-06-12T10:00:00".parse().unwrap();
    let result = estimate::collect(&pool, &v, &["159997".to_string()], at).await;
    assert_eq!(result.unwrap_err(), Fault::Unsupported);
    assert_eq!(hits.load(std::sync::atomic::Ordering::SeqCst), 0);
    let calc = estimate::collect(&pool, &v, &["501997".to_string()], at)
        .await
        .unwrap();
    assert_eq!(calc[0]["est_nav"], 1.005);
    server.abort();
    let replay = || Recovery {
        job: Job::Bar,
        codes: vec!["599991".into()],
        frame: serde_json::from_str::<Vec<Frame>>(include_str!("../synthetic.json"))
            .unwrap()
            .remove(0),
    };
    let due = replay().frame.beijing();
    assert!(recover(&pool, replay(), due).await.is_err());
    remote::health(&pool, "day", &replay().codes, due, "transport_error")
        .await
        .unwrap();
    assert!(recover(&pool, replay(), due + chrono::Duration::hours(25))
        .await
        .is_err());
    assert_eq!(recover(&pool, replay(), due).await.unwrap(), 1);
    assert_eq!(recover(&pool, replay(), due).await.unwrap(), 0);
    let resolved: bool =
        sqlx::query_scalar("SELECT resolved_at IS NOT NULL FROM ingest_failure WHERE job='day'")
            .fetch_one(&pool)
            .await
            .unwrap();
    assert!(resolved);
    pool.close().await;
    sqlx::query(&format!("DROP SCHEMA {schema} CASCADE"))
        .execute(&base)
        .await
        .unwrap();
    base.close().await;
}
