use jkc_ingest::{store, Frame};
use serde_json::Value;

fn sample(i: usize) -> Frame {
    let mut frames: Vec<Frame> = serde_json::from_str(include_str!("../synthetic.json")).unwrap();
    let mut f = frames.remove(i);
    f.trading_days.insert("2026-06-12".parse().unwrap());
    f.codes.insert("599991".into());
    f
}

#[test]
fn decoded_quote_units_and_duplicate() {
    let b = sample(0).collect();
    assert_eq!(b.points.len(), 2);
    let q = &b.points[0];
    assert_eq!(q.data["amount"], 11000.);
    assert_eq!(q.data["volume"], 100);
    assert_eq!(q.data["estimated"], false);
    assert_eq!(q.data["turnover_rate"], 2.);
    assert_eq!(b.points[1].data["close"], 1.1);
}
#[test]
fn fallback_amount_and_disordered_timestamps() {
    let mut f = sample(0);
    f.quotes[0] = f.quotes[0].replace("~1.1~2", "~~2");
    f.quotes[1] = f.quotes[1].replace("150000", "145900");
    let b = f.collect();
    assert_eq!(b.points[0].data["estimated"], true);
    assert_eq!(b.points[0].data["amount"], 11000.);
    f.quotes.reverse();
    assert_eq!(f.collect().points, b.points);
}
#[test]
fn no_calendar_no_quotes_nav_still_due() {
    let mut f = sample(1);
    f.trading_days.clear();
    let b = f.collect();
    assert_eq!(b.points.len(), 1);
    assert_eq!(b.points[0].kind, "lsjz");
    assert_eq!(b.points[0].data["purchase_status"], "open");
    assert!(sample(2).collect().points.is_empty());
}
#[test]
fn dirty_and_future_rows_fail() {
    for bad in ["NaN", "-1", "inf", "0", "1e99"] {
        let mut f = sample(1);
        f.quotes[0] = f.quotes[0].replace("~1.10~", &format!("~{bad}~"));
        f.nav.get_mut("599991").unwrap()["Data"]["LSJZList"][0]["DWJZ"] = bad.into();
        let b = f.collect();
        assert_eq!(b.failed, ["qt", "lsjz"]);
        assert!(b.points.is_empty());
    }
    let mut f = sample(1);
    f.quotes[0] = f.quotes[0].replace("150000", "220001");
    f.nav.get_mut("599991").unwrap()["Data"]["LSJZList"][0]["FSRQ"] = "2026-06-13".into();
    assert_eq!(f.collect().rejected, 2);
}
#[test]
fn incomplete_quote_rejected_nav_kept() {
    let mut f = sample(1);
    f.codes.insert("599992".into());
    let b = f.collect();
    assert_eq!(b.failed, ["qt", "lsjz"]);
    assert_eq!(b.points.len(), 1);
    assert_eq!(b.points[0].kind, "lsjz");
}
#[test]
fn slot_timezone_ohlc_and_response_errors() {
    let mut f = sample(0);
    f.at = "2026-06-12T12:30:00Z".parse().unwrap();
    f.bars["data"]["sh599991"]["day"][0][3] = "0.9".into();
    assert_eq!(f.collect().failed, ["day"]);
    f.at = "2026-06-12T12:31:00Z".parse().unwrap();
    assert!(f.collect().points.is_empty());
    let mut f = sample(1);
    f.nav.get_mut("599991").unwrap()["ErrCode"] = 1.into();
    assert_eq!(f.collect().failed, ["lsjz"]);
}

#[tokio::test]
#[ignore = "requires isolated local PostgreSQL"]
async fn postgres_to_market() {
    use axum::{
        body::{to_bytes, Body},
        http::Request,
    };
    use tower::ServiceExt;
    let pool = store::connect().await.unwrap();
    store::init(&pool).await.unwrap();
    for pass in 0..2 {
        for i in 0..3 {
            let r = store::run(&pool, sample(i)).await.unwrap();
            assert!(r.batch.failed.is_empty());
            if pass == 1 {
                assert_eq!((r.staged, r.daily), (0, 0));
            }
        }
    }
    let count: i64 = sqlx::query_scalar(
        "SELECT count(*) FROM ingest_point WHERE code='599991' AND day='2026-06-12'",
    )
    .fetch_one(&pool)
    .await
    .unwrap();
    assert_eq!(count, 3);
    let app = jkc_market::router(Some(pool.clone()));
    for path in ["/api/v1/funds?search=599991", "/api/v1/funds/599991"] {
        let response = app
            .clone()
            .oneshot(Request::builder().uri(path).body(Body::empty()).unwrap())
            .await
            .unwrap();
        assert_eq!(response.status(), 200);
        let body: Value =
            serde_json::from_slice(&to_bytes(response.into_body(), 65536).await.unwrap()).unwrap();
        let d = &body["data"];
        let row = if d.is_array() { &d[0] } else { d };
        assert_eq!(row["code"], "599991");
        for (key, value) in [
            ("nav", 1.),
            ("price", 1.1),
            ("premium_rate", 10.),
            ("amount", 11000.),
            ("volume", 100.),
            ("turnover_rate", 2.),
        ] {
            assert_eq!(row[key].as_f64(), Some(value), "{key}");
        }
    }
    let instant = "2026-06-12T07:00:00Z"
        .parse::<chrono::DateTime<chrono::Utc>>()
        .unwrap();
    for delta in [-1, 360] {
        assert!(
            store::fresh_quotes(&pool, instant + chrono::Duration::seconds(delta))
                .await
                .unwrap()
                .is_empty()
        );
    }
    let quotes = store::fresh_quotes(&pool, instant + chrono::Duration::seconds(359))
        .await
        .unwrap();
    assert_eq!(quotes.len(), 1);
    let feed = std::sync::Arc::new(jkc_market::Feed {
        trading: true,
        quotes: quotes
            .into_iter()
            .map(|q| {
                (
                    q.code,
                    jkc_market::math::Quote {
                        price: Some(q.price),
                        amount: Some(q.amount),
                        volume: Some(q.volume),
                        change_pct: q.change_pct,
                        turnover_rate: q.turnover_rate,
                        ..Default::default()
                    },
                )
            })
            .collect(),
    });
    let live = jkc_market::with_feed(Some(pool.clone()), move || feed.clone());
    let resp = live
        .oneshot(
            Request::builder()
                .uri("/api/v1/funds")
                .body(Body::empty())
                .unwrap(),
        )
        .await
        .unwrap();
    let body: Value =
        serde_json::from_slice(&to_bytes(resp.into_body(), 65536).await.unwrap()).unwrap();
    assert_eq!(body["meta"]["realtime_available"], true);
    assert_eq!(body["data"][0]["price"], 1.1);
    pool.close().await;
}

#[test]
fn threshold_counts_distinct_codes_and_checks_symbol() {
    let mut frame = sample(0);
    let line = frame.quotes[0].clone();
    for i in 2..=5 {
        let code = format!("59999{i}");
        frame.codes.insert(code.clone());
        if i < 5 {
            frame.quotes.push(line.replace("599991", &code));
        }
    }
    let count = |f: &Frame| f.collect().points.iter().filter(|p| p.kind == "qt").count();
    assert_eq!(count(&frame), 4);
    frame.quotes.pop();
    frame.quotes.push(line.replacen("599991", "599995", 1));
    assert_eq!(count(&frame), 0);
}

#[test]
fn no_unscheduled_nav_backfill() {
    let mut frame = sample(1);
    let rows = frame.nav.get_mut("599991").unwrap()["Data"]["LSJZList"]
        .as_array_mut()
        .unwrap();
    rows.push(serde_json::json!({"DWJZ":"0.91","FSRQ":"2026-06-11"}));
    assert_eq!(
        frame
            .collect()
            .points
            .iter()
            .filter(|p| p.kind == "lsjz")
            .count(),
        1
    );
    frame.nav.get_mut("599991").unwrap()["Data"]["LSJZList"][0]["DWJZ"] = Value::Null;
    assert_eq!(frame.collect().failed, ["lsjz"]);
}
