use super::*;
use crate::{estimate, mock, remote, vendor::Fault};

fn sample() -> Input {
    serde_json::from_str(include_str!("../batch.sample.json")).unwrap()
}
#[test]
fn classification_and_input_boundaries() {
    let raw:Input=serde_json::from_str(r#"{"as_of":"2026-06-12","listings":[{"sys_key":"?code=159998","jjlb":"ETF","jjjcurl":"?name=深市样本ETF&x=1"},{"f12":"501998","f14":"沪市样本"}]}"#).unwrap();
    raw.check().unwrap();
    assert_eq!(classify(&raw.listings[1]).unwrap(), "LOF");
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
    // A date in a historical map, including a plausible quarter end, is not evidence.
    let codes = ["501997".to_string()];
    sqlx::query(
        "INSERT INTO fund_est_nav(code,trade_date,snapshot_time,nav,est_nav,est_change_pct)
        VALUES ('501997','2026-06-12','2026-06-12 09:55:00+08',0.9,1.234,23.4)",
    )
    .execute(&pool)
    .await
    .unwrap();
    for legacy in ["2026-03-01", "2026-03-31", "2025-12-31"] {
        sqlx::query(
            "UPDATE fund_asset_map SET report_date=$1::text::date WHERE fund_code='501997'",
        )
        .bind(legacy)
        .execute(&pool)
        .await
        .unwrap();
        assert_eq!(
            estimate::collect(&pool, &v, &codes, at).await.unwrap_err(),
            Fault::Unverified
        );
    }
    sqlx::raw_sql(
        r#"UPDATE fund_asset_map SET report_date='2026-03-01' WHERE fund_code='501997';
        INSERT INTO fund_holdings(code,quarter,report_date,holdings) VALUES
            ('501997','2026Q1',NULL,'[{"code":"600001","pct":10}]');"#,
    )
    .execute(&pool)
    .await
    .unwrap();
    assert_eq!(
        estimate::collect(&pool, &v, &codes, at).await.unwrap_err(),
        Fault::Unverified
    );
    sqlx::query("UPDATE fund_holdings SET report_date='2026-03-31' WHERE code='501997'")
        .execute(&pool)
        .await
        .unwrap();
    assert_eq!(
        estimate::collect(&pool, &v, &codes, at).await.unwrap_err(),
        Fault::Unverified
    );
    sqlx::query("INSERT INTO ingest_holding_evidence(code,source,quarter,report_date,holdings)
         SELECT code,'official_statement',quarter,report_date,holdings FROM fund_holdings WHERE code='501997'")
         .execute(&pool).await.unwrap();
    sqlx::query("UPDATE fund_asset_map SET weight=11 WHERE fund_code='501997'")
        .execute(&pool)
        .await
        .unwrap();
    assert_eq!(
        estimate::collect(&pool, &v, &codes, at).await.unwrap_err(),
        Fault::Invalid
    );
    sqlx::query(
        "UPDATE fund_asset_map SET weight=10,report_date='2026-06-01' WHERE fund_code='501997'",
    )
    .execute(&pool)
    .await
    .unwrap();
    assert_eq!(
        estimate::collect(&pool, &v, &codes, at).await.unwrap_err(),
        Fault::Unverified
    );
    sqlx::query("UPDATE fund_asset_map SET report_date='2026-03-01' WHERE fund_code='501997'")
        .execute(&pool)
        .await
        .unwrap();
    sqlx::query("UPDATE fund_holdings SET report_date=NULL WHERE code='501997'")
        .execute(&pool)
        .await
        .unwrap();
    assert_eq!(
        estimate::collect(&pool, &v, &codes, at).await.unwrap_err(),
        Fault::Unverified
    );
    sqlx::query("UPDATE fund_holdings SET report_date='2026-03-31' WHERE code='501997'")
        .execute(&pool)
        .await
        .unwrap();
    assert_eq!(hits.load(std::sync::atomic::Ordering::SeqCst), 0);
    // Later valid holdings and proof cannot make the old slice visible or set the basis.
    assert_eq!(
        sqlx::query_scalar::<_, i64>("SELECT count(*) FROM fund_est_verified")
            .fetch_one(&pool)
            .await
            .unwrap(),
        0
    );
    let calc = estimate::collect(&pool, &v, &["501997".to_string()], at)
        .await
        .unwrap();
    assert_eq!(calc[0]["est_nav"], 1.005);
    remote::health(&pool, "estimate", &codes, at, "running")
        .await
        .unwrap();
    remote::slot_health(&pool, &codes, at, "cancelled").await;
    let state = || {
        sqlx::query_scalar::<_, String>("SELECT outcome FROM ingest_watch WHERE job='estimate'")
            .fetch_one(&pool)
    };
    assert_eq!(state().await.unwrap(), "cancelled");
    remote::tasks(&pool, &v, &codes, &[Job::Estimate], at, at, true)
        .await
        .unwrap();
    assert_eq!(state().await.unwrap(), "complete");
    assert_eq!(
        sqlx::query_scalar::<_, i64>("SELECT count(*) FROM fund_est_verified")
            .fetch_one(&pool)
            .await
            .unwrap(),
        1
    );
    let proof:serde_json::Value=sqlx::query_scalar("SELECT e.inputs FROM fund_est_evidence e JOIN fund_est_nav a USING(code,trade_date,snapshot_time)
        WHERE e.slice=to_jsonb(a) AND e.source='official_statement' AND e.report_date='2026-03-31'")
        .fetch_one(&pool).await.unwrap();
    let pairs: Vec<(f64, Option<f64>)> = serde_json::from_value(proof["pairs"].clone()).unwrap();
    assert_eq!(
        jkc_market::math::estimate(
            proof["base"].as_f64().unwrap(),
            &pairs,
            proof["index_change"].as_f64()
        )
        .unwrap()
        .nav,
        1.005
    );
    assert_eq!(sqlx::query_scalar::<_,i64>("SELECT count(*) FROM fund_est_nav a LEFT JOIN fund_est_evidence e USING(code,trade_date,snapshot_time) WHERE e.code IS NULL").fetch_one(&pool).await.unwrap(),1);
    assert!(sqlx::query_scalar::<_, bool>(
        "SELECT resolved_at IS NOT NULL FROM ingest_failure WHERE job='estimate'"
    )
    .fetch_one(&pool)
    .await
    .unwrap());
    sqlx::query("UPDATE ingest_health SET status='running' WHERE job='estimate'")
        .execute(&pool)
        .await
        .unwrap();
    remote::slot_health(&pool, &codes, at, "timeout").await;
    assert_eq!(state().await.unwrap(), "complete");
    sqlx::query("UPDATE fund_holdings SET report_date=NULL WHERE code='501997'")
        .execute(&pool)
        .await
        .unwrap();
    assert_eq!(state().await.unwrap(), "empty");
    assert_eq!(
        sqlx::query_scalar::<_, i64>("SELECT estimates FROM ingest_freshness")
            .fetch_one(&pool)
            .await
            .unwrap(),
        0
    );
    server.abort();
    let scope = vec!["599991".to_string()];
    let close: chrono::NaiveDateTime = "2026-06-13T08:30:00".parse().unwrap();
    let minutes = chrono::Duration::minutes(5);
    assert!(
        !crate::worker::archive_due(&pool, &scope, close - minutes, close)
            .await
            .unwrap()
    );
    assert!(
        crate::worker::archive_due(&pool, &scope, close + minutes, close)
            .await
            .unwrap()
    );
    assert!(
        !crate::worker::archive_due(&pool, &["599992".into()], close + minutes, close)
            .await
            .unwrap()
    );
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
