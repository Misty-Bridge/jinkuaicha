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
    INSERT INTO fund_fee(code,purchase_status,purchase_fee_rate) VALUES ('000001','restricted',0),('000002','open',0);
    INSERT INTO fund_holdings(code,quarter,report_date,holdings) VALUES ('000001','2025Q4','2025-12-31','[{\"code\":\"A\",\"pct\":20}]');
    INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,snapshot_time) VALUES
     ('000001','2026-01-05',9,9.1,'2026-01-05 10:00+08');
    WITH fresh AS (INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,snapshot_time) VALUES
     ('000001','2026-01-05',1,1.02,'2026-01-05 17:20+08'),
     ('000001','2026-01-05',1,1.03,'2026-01-05 18:20+08'),
     ('000001','2026-01-04',1,1.02,'2026-01-04 15:10+08'),
     ('000001','2026-01-04',1,1.03,'2026-01-04 15:10:01+08'),
     ('000001','2026-01-03',1,1.04,'2026-01-03 09:30+08'),
     ('000001','2026-01-03',1.03,1.05,'2026-01-03 15:05+08') RETURNING *)
    INSERT INTO fund_est_evidence
    SELECT a.code,a.trade_date,a.snapshot_time,'official_statement',h.quarter,h.report_date,h.holdings,
           1,jsonb_build_object('model','jkc_market.estimate.v1','base',a.nav,'nav_date',a.trade_date,
             'weights',jsonb_build_array(jsonb_build_array('sh600001',20)),
             'pairs',jsonb_build_array(jsonb_build_array(20,10)),'index',null,'index_change',null,
             'observed_beijing',jsonb_build_object('sh600001',a.snapshot_time AT TIME ZONE 'Asia/Shanghai')),to_jsonb(a) FROM fresh a JOIN fund_holdings h USING(code);
    SET LOCAL TIME ZONE 'America/New_York';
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
    sqlx::raw_sql("SAVEPOINT lost_proof; DELETE FROM fund_est_evidence")
        .execute(&pool)
        .await
        .unwrap();
    let hidden = request(&app, "/1/chart?days=3", 200).await;
    assert!(hidden["data"]
        .as_array()
        .unwrap()
        .iter()
        .all(|r| r["est_nav"].is_null()));
    sqlx::raw_sql("ROLLBACK TO lost_proof; RELEASE lost_proof")
        .execute(&pool)
        .await
        .unwrap();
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
    complete_selection(&app).await;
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
                estimate_time: Some(chrono::Utc::now().to_rfc3339()),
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
        request(&app, "?show_suspended=true&sort=est_premium_rate", 200).await["data"][0]["code"],
        "000001"
    );
    assert!(request(&app, "/2", 200).await["data"]["est_nav"].is_null());
    assert!(request(&app, "/2/est_nav", 200).await["data"].is_null());
    let rt = request(&app, "?show_suspended=true&amount_min=12000", 200).await;
    assert_eq!(rt["meta"]["total"], 1);
    assert_eq!(rt["data"][0]["premium_rate"], 20.);
    sqlx::raw_sql("UPDATE fund_holdings SET report_date=NULL WHERE code='000002'")
        .execute(&pool)
        .await
        .unwrap();
    let unverified = request(&app, "/2", 200).await;
    assert!(unverified["data"]["est_nav"].is_null());
    assert_eq!(unverified["data"]["price"], 1.2);
    assert!(request(&app, "/2/est_nav", 200).await["data"].is_null());
    sqlx::raw_sql("ALTER MATERIALIZED VIEW fund_snapshot RENAME TO full_snapshot;
        CREATE VIEW fund_snapshot AS SELECT code,name,market,fund_type,trade_date,close,nav,premium_rate,
        turnover_rate,change_pct,amount,volume FROM full_snapshot;
        ALTER VIEW fund_est_verified RENAME TO hidden_verified; ALTER TABLE fund_est_nav RENAME TO all_slices;").execute(&pool).await.unwrap();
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

async fn no_mapping_fallback(pool: &sqlx::PgPool, app: &Router) {
    sqlx::raw_sql(
        "SAVEPOINT unreliable_dates;
        UPDATE fund_holdings SET report_date=NULL WHERE code IN ('000001','000002');
        INSERT INTO fund_asset_map VALUES ('000002','600001','2000-01-01',20,now());",
    )
    .execute(pool)
    .await
    .unwrap();
    // The legacy saver could synthesize both month starts and quarter ends.
    for variant in 0_i32..3 {
        sqlx::query(
            "UPDATE fund_asset_map fm SET report_date=CASE $1::int
            WHEN 0 THEN (date_trunc('quarter',t.at_day::timestamp)-interval '1 month')::date
            WHEN 1 THEN date_trunc('quarter',t.at_day::timestamp)::date-1
            ELSE t.at_day+10 END
            FROM (VALUES ('000001',date '2026-01-05'),
                         ('000002',(now() AT TIME ZONE 'Asia/Shanghai')::date)) t(code,at_day)
            WHERE fm.fund_code=t.code",
        )
        .bind(variant)
        .execute(pool)
        .await
        .unwrap();
        let chart = &request(app, "/1/chart?days=1", 200).await["data"][0];
        assert_eq!(chart["price"], 1.1);
        for field in ["est_nav", "est_nav_time", "est_nav_error"] {
            assert!(chart[field].is_null());
        }
        let detail = request(app, "/2", 200).await;
        let list = request(
            app,
            "?codes=2&show_suspended=true&sort=est_premium_rate",
            200,
        )
        .await;
        for row in [&detail["data"], &list["data"][0]] {
            assert_eq!(row["code"], "000002");
            assert_eq!(row["price"], 1.2);
            assert_eq!(row["nav"], 1.);
            for field in ["est_nav", "est_nav_time", "est_premium_rate"] {
                assert!(row[field].is_null());
            }
        }
        assert!(request(app, "/2/est_nav", 200).await["data"].is_null());
    }
    sqlx::raw_sql("ROLLBACK TO SAVEPOINT unreliable_dates; RELEASE SAVEPOINT unreliable_dates;")
        .execute(pool)
        .await
        .unwrap();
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
      INSERT INTO fund_holdings(code,report_date,holdings) VALUES('000002',(now() AT TIME ZONE 'Asia/Shanghai')::date,'[{"code":"600001","pct":20}]');
      WITH clock AS (SELECT now() AT TIME ZONE 'Asia/Shanghai' AS t)
      INSERT INTO ingest_point(kind,code,day,observed,data)
      SELECT 'qt',code,t::date,
          CASE WHEN age=359 THEN greatest(t-interval '359 seconds',date_trunc('day',t))
               ELSE t-age*interval '1 second' END,
          '{"suspension_status":"suspended","price":1.2,"volume":200,"amount":24000,"turnover_rate":4,"change_pct":2.5}'::jsonb
      FROM clock CROSS JOIN (VALUES ('000002',359),('000003',360),('000004',-1)) cases(code,age);
      INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,snapshot_time)
        SELECT code,day,1,1.7,now() FROM ingest_point WHERE code='000002';
      UPDATE fund_holdings SET report_date=date_trunc('quarter',now() AT TIME ZONE 'Asia/Shanghai')::date-1 WHERE code='000002';
      UPDATE fund_holdings SET quarter=to_char(report_date,'YYYY"Q"Q') WHERE code='000002';
      INSERT INTO ingest_holding_evidence(code,source,quarter,report_date,holdings)
      SELECT code,'official_statement',quarter,report_date,holdings FROM fund_holdings WHERE code='000002';
    "#,).execute(pool).await.unwrap();
    let old = request(app, "/2", 200).await;
    assert!(old["data"]["est_nav"].is_null());
    assert_eq!(old["data"]["price"], 1.2);
    assert_eq!(old["data"]["nav"], 1.);
    assert_eq!(old["data"]["holdings"].as_array().unwrap().len(), 1);
    assert!(request(app, "/2/est_nav", 200).await["data"].is_null());
    sqlx::raw_sql(r#"
      WITH fresh AS (INSERT INTO fund_est_nav(code,trade_date,nav,est_nav,est_change_pct,coverage,snapshot_time)
        SELECT code,day,1,1.02,2,40,observed AT TIME ZONE 'Asia/Shanghai' FROM ingest_point WHERE code='000002' RETURNING *)
      INSERT INTO fund_est_evidence
      SELECT a.code,a.trade_date,a.snapshot_time,h.source,h.quarter,h.report_date,h.holdings,
             h.revision,jsonb_build_object('model','jkc_market.estimate.v1','base',a.nav,'nav_date',a.trade_date,
             'weights',jsonb_build_array(jsonb_build_array('sh600001',20)),
             'pairs',jsonb_build_array(jsonb_build_array(20,10)),'index',null,'index_change',null,
             'observed_beijing',jsonb_build_object('sh600001',a.snapshot_time AT TIME ZONE 'Asia/Shanghai')),to_jsonb(a) FROM fresh a JOIN ingest_holding_evidence h USING(code);
      SET LOCAL TIME ZONE 'Asia/Shanghai';
    "#,
    )
    .execute(pool)
    .await
    .unwrap();
    let list = request(
        app,
        "?show_suspended=true&sort=est_premium_rate&size=1&order=desc",
        200,
    )
    .await;
    assert_eq!(list["meta"]["data_type"], "realtime");
    assert_eq!(list["data"][0]["code"], "000002");
    assert_eq!(list["data"][0]["est_premium_rate"], 17.65);
    assert_eq!(
        request(app, "?show_suspended=true&amount_min=24000", 200).await["meta"]["total"],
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
    assert_eq!(
        request(app, "/2/profit", 200).await["data"]["available"],
        false
    );
    sqlx::raw_sql("UPDATE ingest_point SET data=data-'suspension_status' WHERE code='000002'")
        .execute(pool)
        .await
        .unwrap();
    assert_eq!(request(app, "/2/profit", 200).await["data"]["amount"], 195.);
    // A later page reads the same fresh quote and slice as estimate sorting.
    let later = request(app, "?sort=code&order=asc&page=2&size=1", 200).await;
    assert_eq!(later["data"][0]["code"], "000002");
    assert_eq!(later["data"][0]["est_source"], "slice");
    assert_eq!(later["data"][0]["est_nav"], 1.02);
    assert_eq!(later["data"][0]["price"], 1.2);
    assert!(later["data"][0]["fetched_at"].is_string());
    let empty = request(app, "?sort=code&order=asc&page=500&size=1", 200).await;
    assert_eq!(empty["data"], serde_json::json!([]));
    assert_eq!(empty["meta"]["kpi"], later["meta"]["kpi"]);
    assert_eq!(empty["meta"]["total"], later["meta"]["total"]);
    sqlx::raw_sql("UPDATE fund_info SET aum=123.45 WHERE code='000200'")
        .execute(pool)
        .await
        .unwrap();
    let by_aum = request(app, "?sort=aum&order=desc&size=1", 200).await;
    assert_eq!(by_aum["data"][0]["code"], "000200");
    assert_eq!(by_aum["data"][0]["aum"], 123.45);
    no_mapping_fallback(pool, app).await;
    for days in [None, Some(-1), Some(201), Some(200)] {
        sqlx::query("UPDATE fund_holdings SET report_date=(now() AT TIME ZONE 'Asia/Shanghai')::date-$1::int WHERE code='000002'").bind(days).execute(pool).await.unwrap();
        let valid = days == Some(200);
        assert_eq!(
            request(app, "/2", 200).await["data"]["est_nav"].is_number(),
            valid
        );
        assert_eq!(
            request(app, "/2/est_nav", 200).await["data"].is_object(),
            valid
        );
    }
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
    sqlx::raw_sql("UPDATE fund_est_nav SET coverage=45 WHERE code='000002'")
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
    sqlx::raw_sql("UPDATE fund_holdings SET report_date=NULL WHERE code='000001'")
        .execute(pool)
        .await
        .unwrap();
    let unknown = request(app, "/1", 200).await;
    assert!(unknown["data"]["report_date"].is_null());
    assert_eq!(unknown["data"]["holdings"].as_array().unwrap().len(), 1);
    assert!(request(app, "/1/chart?days=1", 200).await["data"][0]["est_nav"].is_null());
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

async fn selection_query(app: &Router, body: Value, status: u16) -> Value {
    let response = app
        .clone()
        .oneshot(
            Request::post("/api/v1/funds/query")
                .header("content-type", "application/json")
                .body(Body::from(body.to_string()))
                .unwrap(),
        )
        .await
        .unwrap();
    assert_eq!(response.status().as_u16(), status);
    assert!(response.headers()["cache-control"]
        .to_str()
        .unwrap()
        .contains("no-store"));
    let result: Value =
        serde_json::from_slice(&to_bytes(response.into_body(), 2_000_000).await.unwrap()).unwrap();
    assert_eq!(result["code"], if status == 200 { 0 } else { status });
    assert!(result.get("codes").is_none() && result["meta"].get("codes").is_none());
    result
}

#[tokio::test]
async fn private_query_limits() {
    use serde_json::json;
    let app = jkc_market::router(None);
    for invalid in [
        json!({"codes":[]}),
        json!({"codes":["1"]}),
        json!({"codes":["000001"],"user_id":1}),
        json!({"codes":["000001"],"size":101}),
        json!({"codes":vec!["000001";5001]}),
    ] {
        selection_query(&app, invalid, 422).await;
    }
    selection_query(&app, json!({"codes":vec!["000001";5000]}), 503).await;
    selection_query(&app, json!({"codes":vec!["000001";8000]}), 413).await;
    request(
        &app,
        &format!("?codes={}", vec!["000001"; 101].join(",")),
        422,
    )
    .await;
}

async fn complete_selection(app: &Router) {
    use serde_json::json;
    let mut codes: Vec<_> = (1..=207).map(|n| format!("{n:06}")).collect();
    codes.push("000001".to_owned());
    codes.push("999999".to_owned());
    let mut all = vec![];
    for page in 1..=3 {
        let page = selection_query(
            app,
            json!({"codes":codes,"page":page,"size":100,"sort":"code","order":"desc"}),
            200,
        )
        .await;
        assert_eq!(page["meta"]["total"], 207);
        assert_eq!(page["meta"]["kpi"]["premium_count"], 207);
        assert_eq!(page["meta"]["total_pages"], 3);
        all.extend(
            page["data"]
                .as_array()
                .unwrap()
                .iter()
                .map(|r| r["code"].as_str().unwrap().to_owned()),
        );
    }
    assert_eq!(
        all,
        (1..=207)
            .rev()
            .map(|n| format!("{n:06}"))
            .collect::<Vec<_>>()
    );
    let end = selection_query(
        app,
        json!({"codes":codes,"search":"207","premium_min":10,"amount_min":11000,"size":1}),
        200,
    )
    .await;
    assert_eq!(end["meta"]["total"], 1);
    assert_eq!(end["data"][0]["code"], "000207");
    let empty = selection_query(app, json!({"codes":codes,"premium_max":9}), 200).await;
    assert_eq!(empty["meta"]["total"], 0);
    assert_eq!(empty["meta"]["kpi"]["premium_count"], 0);
}

#[tokio::test]
#[ignore = "isolated loopback PG, synthetic board counts only"]
async fn homepage_defaults() {
    use sqlx::postgres::PgPoolOptions;
    let pool = PgPoolOptions::new()
        .max_connections(1)
        .connect("postgresql://postgres@127.0.0.1:55432/jkc_market?sslmode=disable")
        .await
        .unwrap();
    sqlx::raw_sql("BEGIN; CREATE SCHEMA market_boards; SET LOCAL search_path=market_boards;")
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&pool)
        .await
        .unwrap();
    // Synthetic members include unmatched codes, missing premiums and explicit blocks.
    sqlx::raw_sql("
      CREATE TEMP TABLE fixture AS
        SELECT c, i, lpad((base+i)::text,6,'0') AS code, n,missing,blocked
        FROM (VALUES ('ETF',100000,240,220,0,17),('LOF',200000,150,130,6,11)) boards(c,base,members,n,missing,blocked)
        CROSS JOIN LATERAL generate_series(1,members) i;
      INSERT INTO fund_category SELECT code,c FROM fixture;
      INSERT INTO fund_info(code,name,market) SELECT code,'样本'||i,'SH' FROM fixture WHERE i<=n;
      INSERT INTO fund_daily(code,trade_date,close,nav,premium_rate,suspension_status)
        SELECT code,'2026-01-05',CASE WHEN i>missing THEN 1 END,CASE WHEN i>missing THEN 1 END,
          CASE WHEN i>missing THEN 0 END,CASE WHEN i BETWEEN missing+1 AND missing+3 THEN 'suspended' END
        FROM fixture WHERE i<=n;
      INSERT INTO fund_fee(code,purchase_status)
        SELECT code,'suspended' FROM fixture WHERE i BETWEEN missing+4 AND missing+3+blocked;
      REFRESH MATERIALIZED VIEW fund_snapshot;
    ").execute(&pool).await.unwrap();
    let app = jkc_market::router(Some(pool.clone()));
    for (mode, total, rate, active, visible) in
        [("etf", 220, 220, 217, 200), ("lof", 130, 124, 121, 110)]
    {
        for (opts, expected) in [
            (
                "&show_missing_premium=true&show_suspended=true&show_unpurchasable=true",
                total,
            ),
            ("&show_suspended=true&show_unpurchasable=true", rate),
            ("&show_unpurchasable=true", active),
            ("", visible),
        ] {
            let r = request(&app, &format!("?filter_mode={mode}&size=1{opts}"), 200).await;
            assert_eq!(r["meta"]["total"], expected);
            assert_eq!(r["meta"]["kpi"]["flat_count"], expected.min(rate));
        }
    }
    let selected = serde_json::json!({"codes":["200001","200007","200010","200130"]});
    assert_eq!(
        selection_query(&app, selected.clone(), 200).await["meta"]["total"],
        1
    );
    let mut shown = selected;
    for k in [
        "show_missing_premium",
        "show_suspended",
        "show_unpurchasable",
    ] {
        shown[k] = Value::Bool(true);
    }
    assert_eq!(selection_query(&app, shown, 200).await["meta"]["total"], 4);
    assert_eq!(
        request(&app, "/batch?codes=200001,200007,200010", 200).await["data"]
            .as_array()
            .unwrap()
            .len(),
        3
    );
    assert_eq!(
        request(&app, "/200010", 200).await["data"]["can_purchase"],
        false
    );
    assert_eq!(
        request(&app, "/200007", 200).await["data"]["is_suspended"],
        true
    );
    sqlx::raw_sql(
        "UPDATE fund_daily SET close=1.1,premium_rate=10 WHERE code='200129';
        UPDATE fund_daily SET close=0.9,premium_rate=-10 WHERE code='200010';
        REFRESH MATERIALIZED VIEW fund_snapshot;",
    )
    .execute(&pool)
    .await
    .unwrap();
    for (code, reason) in [
        ("200129", "缺少有效申购费率"),
        ("200010", "缺少有效赎回费率"),
    ] {
        let result = request(&app, &format!("/{code}/profit"), 200).await;
        assert_eq!(result["data"]["available"], false);
        assert_eq!(result["data"]["reason"], reason);
    }
    sqlx::raw_sql("UPDATE fund_fee SET purchase_limit=1,redemption_fee_rate=0 WHERE code='200010'")
        .execute(&pool)
        .await
        .unwrap();
    let sell = request(&app, "/200010/profit", 200).await;
    assert_eq!(sell["data"]["available"], true);
    assert_eq!(sell["data"]["capital"], 1000.);
    assert_eq!(sell["data"]["amount"], 95.);
    sqlx::raw_sql("UPDATE fund_fee SET redeem_status='suspended' WHERE code='200010'")
        .execute(&pool)
        .await
        .unwrap();
    assert_eq!(
        request(&app, "/200010/profit", 200).await["data"]["available"],
        false
    );
    sqlx::raw_sql("ROLLBACK").execute(&pool).await.unwrap();
}

#[tokio::test]
#[ignore = "isolated loopback PostgreSQL only"]
async fn profit_detail_parity() {
    let pool = sqlx::postgres::PgPoolOptions::new()
        .max_connections(1)
        .connect("postgresql://postgres@127.0.0.1:55432/jkc_market?sslmode=disable")
        .await
        .unwrap();
    sqlx::raw_sql("BEGIN;CREATE SCHEMA market_profit;SET LOCAL search_path=market_profit;")
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../../ingest/schema.sql"))
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql(r#"
        INSERT INTO fund_info(code,name,market)
        SELECT lpad(i::text,6,'0'),'sample','SH' FROM generate_series(1,12)i;
        INSERT INTO fund_daily(code,trade_date,close,nav,premium_rate)
        SELECT code,current_date-1,CASE WHEN code<>'000008' THEN 128.158 END,
            CASE WHEN code<>'000007' THEN 128 END,
            CASE code WHEN '000002' THEN -2.3456 WHEN '000003' THEN NULL WHEN '000004' THEN 0
                WHEN '000006' THEN -5 WHEN '000009' THEN 3.2178 ELSE 0.1234 END
        FROM fund_info;
        INSERT INTO fund_fee(code,purchase_fee_rate,redemption_fee_rate,purchase_limit,purchase_status,redeem_status)
        SELECT code,CASE WHEN code='000005' THEN -1 WHEN code='000010' THEN NULL ELSE 0 END,
            CASE WHEN code='000006' THEN -0.1 ELSE 0.1 END,
            CASE WHEN code='000002' THEN 0 WHEN code='000009' THEN 500 END,
            CASE WHEN code='000002' THEN 'suspended' ELSE 'open' END,
            CASE WHEN code='000009' THEN 'suspended' ELSE 'open' END
        FROM fund_info WHERE code<>'000011';
        REFRESH MATERIALIZED VIEW fund_snapshot;
        INSERT INTO trade_calendar VALUES ((now() AT TIME ZONE 'Asia/Shanghai')::date,true);
    "#).execute(&pool).await.unwrap();
    let app = jkc_market::router(Some(pool.clone()));
    let first = request(&app, "/1", 200).await;
    assert_eq!(first["data"]["premium_rate"], 0.12);
    assert_eq!(first["data"]["profit_premium_rate"], 0.1234);
    assert!(first["data"].get("_profit_snapshot").is_none());
    assert!(request(&app, "?size=1", 200).await["data"][0]
        .get("profit_premium_rate")
        .is_none());
    let default = request(&app, "/1/profit", 200).await;
    assert_eq!(default["data"]["available"], false);
    let custom = request(&app, "/1/profit?commission_min=0&commission_rate=0", 200).await;
    assert_eq!(
        custom["data"]["breakdown"]["premium_rate"],
        first["data"]["profit_premium_rate"]
    );
    assert_eq!(custom["data"]["amount"], 1.23);
    request(&app, "/1/profit?commission_rate=0.00001", 422).await;
    for (code, rate, key, capital, amount) in [
        (2, -2.3456_f64, "discount_rate", 1000., 17.46),
        (9, 3.2178, "premium_rate", 500., 11.09),
    ] {
        let d = request(&app, &format!("/{code}"), 200).await;
        let p = request(&app, &format!("/{code}/profit"), 200).await;
        assert_eq!(d["data"]["profit_premium_rate"], rate);
        assert_eq!(p["data"]["breakdown"][key], rate.abs());
        assert_eq!(p["data"]["capital"], capital);
        assert_eq!(p["data"]["amount"], amount);
    }
    for (code, rate, reason) in [
        (3, None, "数据不足"),
        (4, Some(0.), "无折溢价"),
        (5, Some(0.1234), "缺少有效申购费率"),
        (6, Some(-5.), "缺少有效赎回费率"),
        (7, None, "数据不足"),
        (8, None, "数据不足"),
        (10, Some(0.1234), "缺少有效申购费率"),
        (11, Some(0.1234), "缺少有效申购费率"),
    ] {
        let d = request(&app, &format!("/{code}"), 200).await;
        assert_eq!(
            d["data"].get("profit_premium_rate"),
            Some(&serde_json::json!(rate))
        );
        let p = request(&app, &format!("/{code}/profit"), 200).await;
        assert_eq!(p["data"]["available"], false);
        assert_eq!(p["data"]["reason"], reason);
    }
    // Exact binary ties: 100/128 and 300/128 percentage points.
    for (price, expected) in [
        (129, 0.7812_f64),
        (131, 2.3438),
        (127, -0.7812),
        (125, -2.3438),
    ] {
        sqlx::query(
            "INSERT INTO ingest_point(kind,code,day,observed,data)
            SELECT 'qt','000012',t::date,t,jsonb_build_object('price',$1::int)
            FROM (SELECT now() AT TIME ZONE 'Asia/Shanghai' AS t) clock
            ON CONFLICT(kind,code,day) DO UPDATE SET data=excluded.data",
        )
        .bind(price)
        .execute(&pool)
        .await
        .unwrap();
        let d = request(&app, "/12", 200).await;
        let p = request(&app, "/12/profit", 200).await;
        assert_eq!(d["data"]["price_source"], "qt");
        assert_eq!(d["data"]["profit_premium_rate"], expected);
        let key = if expected > 0. {
            "premium_rate"
        } else {
            "discount_rate"
        };
        assert_eq!(p["data"]["breakdown"][key], expected.abs());
    }
    sqlx::raw_sql("UPDATE ingest_point SET observed=observed-interval '360 seconds'")
        .execute(&pool)
        .await
        .unwrap();
    let expired = request(&app, "/12", 200).await;
    assert_eq!(expired["data"]["price_source"], "snapshot");
    assert_eq!(expired["data"]["profit_premium_rate"], 0.1234);
    assert_eq!(
        request(&app, "/12/profit", 200).await["data"]["available"],
        false
    );
    sqlx::raw_sql("ROLLBACK").execute(&pool).await.unwrap();
}

#[tokio::test]
#[ignore = "loopback PG, synthetic price boundaries"]
async fn invalid_prices_are_missing_not_discounts() {
    let pool = sqlx::postgres::PgPoolOptions::new()
        .max_connections(1)
        .connect("postgresql://postgres@127.0.0.1:55432/jkc_market?sslmode=disable")
        .await
        .unwrap();
    sqlx::raw_sql("BEGIN; CREATE SCHEMA market_zero; SET LOCAL search_path=market_zero;")
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../../ingest/schema.sql"))
        .execute(&pool)
        .await
        .unwrap();
    sqlx::raw_sql("
      INSERT INTO fund_info(code,name,market) SELECT lpad(i::text,6,'0'),'sample','SH' FROM generate_series(1,8)i;
      INSERT INTO fund_category SELECT code,'LOF' FROM fund_info;
      INSERT INTO fund_fee(code,purchase_status,redemption_fee_rate,purchase_fee_rate)
        SELECT code,CASE WHEN code='000002' THEN 'suspended' ELSE 'open' END,0,0 FROM fund_info;
      INSERT INTO fund_daily(code,trade_date,close,nav,premium_rate) VALUES
        ('000001','2025-01-06',NULL,NULL,NULL),
        ('000002','2025-01-06',0,1,NULL),
        ('000003','2025-01-06',-1,1,-200),
        ('000003','2025-01-03',1.5,1,50),
        ('000004','2025-01-06','NaN',1,-100),
        ('000005','2025-01-06',1,1,0),
        ('000006','2025-01-06',0.9,1,-10),
        ('000007','2025-01-06',1,0,99),
        ('000008','2025-01-06',0,1,-100);
      INSERT INTO trade_calendar VALUES ((now() AT TIME ZONE 'Asia/Shanghai')::date,true);
      INSERT INTO ingest_point(kind,code,day,observed,data)
        SELECT 'qt',code,t::date,t,jsonb_build_object('price',CASE WHEN code='000005' THEN 0 ELSE -1 END)
        FROM fund_info CROSS JOIN (SELECT now() AT TIME ZONE 'Asia/Shanghai' AS t) clock;
      REFRESH MATERIALIZED VIEW fund_snapshot;
    ").execute(&pool).await.unwrap();
    let app = jkc_market::router(Some(pool.clone()));
    let visible = request(
        &app,
        "?filter_mode=lof&sort=premium_rate&order=asc&show_unpurchasable=true",
        200,
    )
    .await;
    assert_eq!(visible["meta"]["total"], 2);
    assert_eq!(visible["data"][0]["code"], "000006");
    assert_eq!(visible["data"][1]["premium_rate"], 0.);
    assert_eq!(visible["data"][1]["price"], 1.);
    assert_eq!(visible["data"][1]["price_source"], "snapshot");
    assert_eq!(visible["meta"]["kpi"]["flat_count"], 1);
    assert_eq!(visible["meta"]["kpi"]["discount_count"], 1);
    assert_eq!(visible["meta"]["kpi"]["avg_premium_rate"], -5.);
    let all = request(
        &app,
        "?show_missing_premium=true&show_unpurchasable=true&sort=premium_rate&order=desc",
        200,
    )
    .await;
    assert_eq!(all["meta"]["total"], 8);
    assert_eq!(all["meta"]["kpi"]["valid_count"], 2);
    assert_eq!(all["data"][0]["code"], "000005");
    assert_eq!(all["data"][1]["code"], "000006");
    assert!(all["data"].as_array().unwrap()[2..]
        .iter()
        .all(|r| r["premium_rate"].is_null()));
    assert_eq!(
        request(&app, "?show_missing_premium=true&premium_max=-50", 200).await["meta"]["total"],
        0
    );
    for i in [1, 2, 3, 4, 8] {
        let d = request(&app, &format!("/{i}"), 200).await;
        for key in [
            "close",
            "price",
            "premium_rate",
            "profit_premium_rate",
            "est_premium_rate",
            "premium_status",
        ] {
            assert!(d["data"][key].is_null(), "{i} {key}");
        }
        assert_eq!(d["data"]["price_source"], "missing");
        assert_eq!(
            request(&app, &format!("/{i}/profit"), 200).await["data"]["available"],
            false
        );
    }
    let chart = request(&app, "/3/chart?days=1", 200).await;
    assert!(chart["data"][0]["price"].is_null());
    assert!(chart["data"][0]["premium_rate"].is_null());
    assert_eq!(chart["data"][0]["avg_premium_3d"], 50.);
    let raw = extra(
        &app,
        "/api/v1/data/fund/3?from_date=2025-01-06&to_date=2025-01-06&fields=close,premium_rate",
        200,
    )
    .await;
    assert_eq!(raw["data"].as_array().unwrap().len(), 1);
    assert!(raw["data"][0]["close"].is_null() && raw["data"][0]["premium_rate"].is_null());
    let injected = jkc_market::with_feed(Some(pool.clone()), || {
        let mut feed = jkc_market::Feed::default();
        for (i, price) in [(2, 0.), (3, -1.), (5, 0.), (6, f64::NAN)] {
            feed.quotes.insert(
                format!("{i:06}"),
                jkc_market::math::Quote {
                    price: Some(price),
                    ..Default::default()
                },
            );
        }
        std::sync::Arc::new(feed)
    });
    assert_eq!(
        request(&injected, "/5", 200).await["data"]["profit_premium_rate"],
        0.
    );
    assert_eq!(
        request(&injected, "/5/profit", 200).await["data"]["available"],
        false
    );
    assert_eq!(
        request(&injected, "/6/profit", 200).await["data"]["amount"],
        95.
    );
    assert!(request(&injected, "/2", 200).await["data"]["price"].is_null());
    assert_eq!(
        request(&injected, "/3/profit", 200).await["data"]["available"],
        false
    );
    sqlx::raw_sql("ROLLBACK").execute(&pool).await.unwrap();
}
