use axum::{
    body::{to_bytes, Body},
    http::Request,
    Router,
};
use serde_json::Value;
use tower::ServiceExt;

async fn request(app: &Router, path: &str, expected: u16) -> Value {
    let res = app
        .clone()
        .oneshot(
            Request::get(format!("/api/v1/funds{path}"))
                .body(Body::empty())
                .unwrap(),
        )
        .await
        .unwrap();
    assert_eq!(res.status().as_u16(), expected, "{path}");
    let data: Value =
        serde_json::from_slice(&to_bytes(res.into_body(), 10_000_000).await.unwrap()).unwrap();
    assert_eq!(data["code"], if expected == 200 { 0 } else { expected });
    data
}

#[tokio::test]
async fn offline_and_validation() {
    let app = jkc_market::router(None);
    for path in ["", "/000001", "/000001/chart", "?size=100"] {
        request(&app, path, 503).await;
    }
    for path in [
        "?size=101",
        "?page=0",
        "?size=x",
        "?premium_min=NaN",
        "/1234567",
        "/000001/chart?days=366",
    ] {
        request(&app, path, 422).await;
    }
}

#[tokio::test]
#[ignore = "local isolated PostgreSQL 17 on loopback only"]
async fn local_postgres() {
    use sqlx::postgres::PgPoolOptions;
    let pool = PgPoolOptions::new()
        .max_connections(1)
        .connect("postgresql://postgres@127.0.0.1:55432/jkc_market?sslmode=disable")
        .await
        .unwrap();
    // One connection and one transaction. No objects remain after disconnect.
    sqlx::raw_sql("BEGIN; CREATE SCHEMA market_test; SET LOCAL search_path=market_test;")
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql("
    INSERT INTO fund_info(code,name,market,fund_type) SELECT lpad(i::text,6,'0'),'样本'||i,'SH','指数' FROM generate_series(1,411) i;
    INSERT INTO fund_category SELECT code,'LOF' FROM fund_info;
    INSERT INTO fund_category VALUES ('000001','ETF');
    INSERT INTO trade_calendar VALUES ('2026-01-05',true),('2026-01-06',false);
    INSERT INTO fund_daily(code,trade_date,close,nav,nav_date,premium_rate,amount,volume,turnover_rate)
    SELECT code,date '2026-01-05'-i,1.1,1,CASE WHEN i>0 THEN date '2026-01-05'-i END,
      CASE WHEN i!=1 THEN 10-i END,11000,100,2 FROM fund_info CROSS JOIN generate_series(0,249) i;
    INSERT INTO fund_fee(code,purchase_status) VALUES ('000001','restricted');
    INSERT INTO fund_holdings(code,quarter,holdings) VALUES ('000001','2025Q4','[{\"code\":\"A\",\"pct\":20}]');
    INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,snapshot_time) VALUES
     ('000001','2026-01-05',1,1.02,'2026-01-05 17:20+08'),
     ('000001','2026-01-05',1,1.03,'2026-01-05 18:20+08'),
     ('000001','2026-01-04',1,1.02,'2026-01-04 15:10+08'),
     ('000001','2026-01-04',1,1.03,'2026-01-04 15:10:01+08'),
     ('000001','2026-01-03',1,1.04,'2026-01-03 09:30+08'),
     ('000001','2026-01-03',1.03,1.05,'2026-01-03 15:05+08');
    INSERT INTO asset_master(code,name,market) VALUES ('600001','样本','SH');
    INSERT INTO asset_daily(code,trade_date,close) VALUES ('600001','2026-01-05',1);
    INSERT INTO fund_asset_map VALUES ('000001','600001','2026-01-05',20,now());
    REFRESH MATERIALIZED VIEW fund_snapshot; ANALYZE fund_daily;
    ").execute(&pool).await.unwrap();
    let app = jkc_market::router(Some(pool.clone()));
    let mut times = vec![];
    for i in 0..8 {
        let t = std::time::Instant::now();
        let data = request(
            &app,
            "?filter_mode=lof&size=100&sort=amount&order=desc",
            200,
        )
        .await;
        if i > 0 {
            times.push(t.elapsed().as_micros());
        }
        assert_eq!(data["data"].as_array().unwrap().len(), 100);
        assert_eq!(data["meta"]["kpi"]["premium_count"], 411);
        assert_eq!(data["meta"]["latest_trading_date"], "2026-01-05");
        assert_eq!(data["data"][0]["avg_premium_3d"], 9.);
        assert_eq!(data["data"][0]["nav_date"], "2026-01-04");
    }
    times.sort();
    println!("411x250, 100 results, HTTP in process + JSON parse, us {times:?}");
    assert_eq!(
        request(&app, "?page=9&size=100", 200).await["meta"]["total"],
        411
    );
    assert_eq!(
        request(
            &app,
            "?search=411&premium_min=10&amount_min=11000&turnover_min=2",
            200
        )
        .await["data"][0]["code"],
        "000411"
    );
    assert_eq!(
        request(&app, "?filter_mode=etf", 200).await["meta"]["total"],
        1
    );
    assert_eq!(
        request(&app, "?codes=1,2&sort=code", 200).await["meta"]["total"],
        2
    );
    assert_eq!(
        request(&app, "/batch?codes=1,2", 200).await["data"]
            .as_array()
            .unwrap()
            .len(),
        2
    );
    let d = request(&app, "/1", 200).await;
    assert_eq!(d["data"]["can_purchase"], true);
    assert_eq!(d["data"]["holding_quarter"], "2025Q4");
    assert_eq!(
        request(&app, "/1/holdings", 200).await["data"]["holdings"][0]["weight"],
        20
    );
    assert!(request(&app, "/1/est_nav", 200).await["data"].is_null());
    assert_eq!(request(&app, "/1/profit", 200).await["data"]["amount"], 95.);
    request(&app, "/1/profit?commission_min=-1", 422).await;
    request(&app, "/999999", 404).await;
    let ch = request(&app, "/1/chart?days=3", 200).await;
    assert_eq!(ch["data"][0]["est_nav"], 1.04);
    assert_eq!(ch["data"][1]["est_nav_error"], 2.);
    assert!(ch["data"][2]["est_nav_realized"].is_null());
    assert_eq!(ch["data"][2]["est_nav"], 1.02);
    for path in [
        "/api/v1/assets",
        "/api/v1/assets/600001",
        "/api/v1/assets/600001/chart",
        "/api/v1/assets/600001/funds",
    ] {
        assert_eq!(
            app.clone()
                .oneshot(Request::get(path).body(Body::empty()).unwrap())
                .await
                .unwrap()
                .status(),
            200
        );
    }
    history_and_events(&app, &pool).await;
    worker_points(&pool, &app).await;
    let app = jkc_market::with_feed(Some(pool.clone()), || {
        let mut feed = jkc_market::Feed {
            trading: true,
            ..Default::default()
        };
        feed.quotes.insert(
            "000002".into(),
            jkc_market::math::Quote {
                price: Some(1.2),
                estimate: jkc_market::math::estimate(1., &[], Some(2.)),
                suspended: Some(true),
                amount: Some(12000.),
                ..Default::default()
            },
        );
        std::sync::Arc::new(feed)
    });
    assert_eq!(
        request(&app, "?show_suspended=false", 200).await["meta"]["total"],
        410
    );
    assert_eq!(
        request(&app, "?sort=est_premium_rate", 200).await["data"][0]["code"],
        "000002"
    );
    let rt = request(&app, "?amount_min=12000", 200).await;
    assert_eq!(rt["meta"]["total"], 1);
    assert_eq!(rt["data"][0]["premium_rate"], 20.);
    sqlx::raw_sql("ALTER MATERIALIZED VIEW fund_snapshot RENAME TO full_snapshot;
        CREATE VIEW fund_snapshot AS SELECT code,name,market,fund_type,trade_date,close,nav,premium_rate,
        turnover_rate,change_pct,amount,volume FROM full_snapshot;
        ALTER TABLE fund_est_nav RENAME TO all_slices;").execute(&pool).await.unwrap();
    assert_eq!(
        request(
            &app,
            "?filter_mode=etf&show_suspended=false&sort=float_share",
            200
        )
        .await["meta"]["total"],
        1
    );
    let legacy = request(&app, "/1/chart?days=1", 200).await;
    assert_eq!(legacy["data"][0]["price"], 1.1);
    assert!(legacy["data"][0]["est_nav_time"].is_null());
    sqlx::raw_sql("ROLLBACK").execute(&pool).await.unwrap();
}

async fn worker_points(pool: &sqlx::PgPool, app: &Router) {
    // All mutations are inside local_postgres's rollback-only transaction.
    // now() is frozen by PostgreSQL until rollback.
    sqlx::raw_sql(include_str!("../../ingest/schema.sql"))
        .execute(pool)
        .await
        .unwrap();
    sqlx::raw_sql(
        r#"
      INSERT INTO trade_calendar VALUES ((now() AT TIME ZONE 'Asia/Shanghai')::date,true)
        ON CONFLICT(trade_date) DO UPDATE SET is_trading=true;
      WITH clock AS (SELECT now() AT TIME ZONE 'Asia/Shanghai' AS t)
      INSERT INTO ingest_point(kind,code,day,observed,data)
      SELECT 'qt',code,t::date,
          CASE WHEN age=359 THEN greatest(t-interval '359 seconds',date_trunc('day',t))
               ELSE t-age*interval '1 second' END,
          '{"suspension_status":"suspended","price":1.2,"volume":200,"amount":24000,"turnover_rate":4,"change_pct":2.5}'::jsonb
      FROM clock CROSS JOIN (VALUES ('000002',359),('000003',360),('000004',-1)) cases(code,age);
      INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,est_change_pct,coverage,snapshot_time)
        SELECT code,day,1,1.02,2,40,observed AT TIME ZONE 'Asia/Shanghai' FROM ingest_point;
    "#,
    )
    .execute(pool)
    .await
    .unwrap();
    let list = request(app, "?sort=est_premium_rate&size=1&order=desc", 200).await;
    assert_eq!(list["meta"]["data_type"], "realtime");
    assert_eq!(list["data"][0]["code"], "000002");
    assert_eq!(list["data"][0]["est_premium_rate"], 17.65);
    assert_eq!(
        request(app, "?amount_min=24000", 200).await["meta"]["total"],
        1
    );
    let row = &request(app, "/2", 200).await["data"];
    assert_eq!(row["price_source"], "qt");
    assert_eq!(row["is_suspended"], true);
    assert_eq!(
        request(app, "?show_suspended=false&codes=2", 200).await["meta"]["total"],
        0
    );
    assert_eq!(row["price"], 1.2);
    assert_eq!(row["close"], 1.1);
    assert_eq!(row["nav"], 1.);
    assert_eq!(row["turnover_rate"], 4.);
    assert_eq!(row["amount"], 24000.);
    assert_eq!(row["est_source"], "slice");
    assert!(row["price_time"].is_string());
    assert_eq!(row["price_time"], row["est_nav_time"]);
    assert_eq!(
        request(app, "/2/est_nav", 200).await["data"]["est_nav_time"],
        row["est_nav_time"]
    );
    assert_eq!(request(app, "/2/profit", 200).await["data"]["amount"], 195.);
    sqlx::raw_sql("UPDATE fund_info SET fund_type='QDII' WHERE code='000002'")
        .execute(pool)
        .await
        .unwrap();
    assert!(request(app, "/2", 200).await["data"]["est_nav"].is_null());
    assert!(request(app, "/2/est_nav", 200).await["data"].is_null());
    sqlx::raw_sql("UPDATE fund_info SET fund_type='指数' WHERE code='000002'")
        .execute(pool)
        .await
        .unwrap();
    for id in ["3", "4"] {
        let stale = request(app, &format!("/{id}"), 200).await;
        assert_eq!(stale["data"]["price_source"], "snapshot");
        assert_eq!(stale["data"]["price"], 1.1);
        assert!(stale["data"]["price_time"].is_null());
        assert!(stale["data"]["est_nav"].is_null());
        assert!(request(app, &format!("/{id}/est_nav"), 200).await["data"].is_null());
    }
    sqlx::raw_sql("UPDATE fund_est_nav SET nav=1.1 WHERE code='000002'")
        .execute(pool)
        .await
        .unwrap();
    let rebased = request(app, "/2", 200).await;
    assert!(rebased["data"]["est_nav"].is_null());
    assert_eq!(rebased["data"]["price"], 1.2);
    sqlx::raw_sql("UPDATE trade_calendar SET is_trading=false WHERE trade_date=(now() AT TIME ZONE 'Asia/Shanghai')::date").execute(pool).await.unwrap();
    let closed = request(app, "?codes=2", 200).await;
    assert_eq!(closed["meta"]["data_type"], "closing");
    assert_eq!(closed["data"][0]["price"], 1.1);
}

async fn extra(app: &Router, path: &str, status: u16) -> Value {
    let res = app
        .clone()
        .oneshot(Request::get(path).body(Body::empty()).unwrap())
        .await
        .unwrap();
    assert_eq!(res.status().as_u16(), status, "{path}");
    serde_json::from_slice(&to_bytes(res.into_body(), 1_000_000).await.unwrap()).unwrap()
}
async fn history_and_events(app: &Router, pool: &sqlx::PgPool) {
    use futures_util::StreamExt;
    let rows=extra(app,"/api/v1/data/fund/1?from_date=2026-01-05&to_date=2026-01-02&fields=close,private&limit=1&page=2",200).await;
    assert_eq!(rows["data"][0]["trade_date"], "2026-01-03");
    assert_eq!(rows["meta"]["total"], 4);
    assert_eq!(rows["meta"]["ignored_fields"][0], "private");
    assert!(rows["data"][0].get("nav").is_none());
    let pair = extra(
        app,
        "/api/v1/data/batch?codes=2,1&from_date=2026-01-05&to_date=2026-01-05",
        200,
    )
    .await;
    assert_eq!(pair["data"][1]["code"], "000002");
    let asset = extra(
        app,
        "/api/v1/data/asset/600001?from_date=2026-01-05&fields=open,close",
        200,
    )
    .await;
    assert_eq!(asset["data"][0]["close"], 1.);
    assert_eq!(asset["meta"]["ignored_fields"][0], "open");
    extra(app, "/api/v1/data/fund/1?limit=101", 422).await;
    extra(app, "/api/v1/data/batch?codes=", 422).await;
    sqlx::raw_sql("UPDATE asset_master SET market='HK' WHERE code='600001'")
        .execute(pool)
        .await
        .unwrap();
    let foreign = request(app, "/1/chart?days=1", 200).await;
    assert!(foreign["data"][0]["est_nav"].is_null());
    assert_eq!(foreign["data"][0]["price"], 1.1);
    sqlx::raw_sql("UPDATE asset_master SET market='SH' WHERE code='600001'")
        .execute(pool)
        .await
        .unwrap();
    let mut streams = vec![];
    for _ in 0..32 {
        let res = app
            .clone()
            .oneshot(Request::get("/api/v1/stream").body(Body::empty()).unwrap())
            .await
            .unwrap();
        assert_eq!(res.status(), 200);
        assert_eq!(res.headers()["content-type"], "text/event-stream");
        streams.push(res.into_body().into_data_stream());
    }
    extra(app, "/api/v1/stream", 429).await;
    let mut stream = streams.pop().unwrap();
    drop(streams);
    let frame = stream.next().await.unwrap().unwrap();
    assert!(std::str::from_utf8(&frame)
        .unwrap()
        .contains("event: ready"));
    sqlx::raw_sql("UPDATE fund_daily SET close=2 WHERE code='000411' AND trade_date='2026-01-05'; REFRESH MATERIALIZED VIEW fund_snapshot;").execute(pool).await.unwrap();
    let frame = tokio::time::timeout(std::time::Duration::from_secs(14), stream.next())
        .await
        .unwrap()
        .unwrap()
        .unwrap();
    assert!(std::str::from_utf8(&frame)
        .unwrap()
        .contains("event: market"));
}
