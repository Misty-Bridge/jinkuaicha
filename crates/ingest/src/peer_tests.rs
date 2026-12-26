use super::*;
use serde_json::json;

fn round(hour: u32) -> Plan {
    Plan {
        enabled: true,
        job: Job::Nav,
        slot: NaiveDate::from_ymd_opt(2026, 6, 12)
            .unwrap()
            .and_hms_opt(hour, 0, 0)
            .unwrap(),
        expected_count: LIMIT,
        inbox: Some(std::env::temp_dir()),
    }
}

fn sample(plan: &Plan, scope: &[String]) -> Frame {
    let mut nav = std::collections::BTreeMap::new();
    for code in scope {
        nav.insert(code.clone(),json!({"ErrCode":0,"Data":{"LSJZList":[{"DWJZ":"1.1000","FSRQ":"2026-06-12","SGZT":"开放","SHZT":"开放"}]}}));
    }
    Frame {
        at: plan
            .slot
            .and_local_timezone(chrono::FixedOffset::east_opt(28800).unwrap())
            .unwrap(),
        trading_days: Default::default(),
        codes: Default::default(),
        quotes: vec![],
        nav,
        bars: serde_json::Value::Null,
    }
}

#[test]
fn boundaries_and_bad_final_group() {
    let mut plan = round(12);
    plan.validate(plan.slot).unwrap();
    let codes: Vec<_> = (510000..512200).map(|i| i.to_string()).collect();
    let mut batches = 0;
    assert!(collect(&plan, plan.slot, &codes, |i, chunk| {
        batches += 1;
        let mut f = sample(&plan, chunk);
        if i == 43 {
            f.nav.remove(&chunk[49]);
        }
        Ok(f)
    })
    .is_err());
    assert_eq!(batches, 44);
    plan.expected_count = 2176;
    let mut last = 0;
    let all = collect(&plan, plan.slot, &codes[..2176], |_, chunk| {
        last = chunk.len();
        Ok(sample(&plan, chunk))
    })
    .unwrap();
    assert_eq!((all.len(), last), (2176, 26));
    assert!(plan
        .validate(plan.slot + chrono::Duration::hours(2))
        .is_err());
    plan.expected_count = 2201;
    assert!(plan.validate(plan.slot).is_err());
    plan.enabled = false;
    assert!(plan.validate(plan.slot).is_err());
}

#[tokio::test]
#[ignore = "isolated local PG, one dedicated connection"]
async fn serial_publication() {
    let pool = store::single_connection().await.unwrap();
    let mut db = pool.acquire().await.unwrap();
    // CREATE fails if that namespace already exists; never reuse other schemas.
    sqlx::raw_sql("CREATE SCHEMA jkc_publish; SET search_path=jkc_publish;")
        .execute(&mut *db)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../../market/schema.sql"))
        .execute(&mut *db)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&mut *db)
        .await
        .unwrap();
    sqlx::raw_sql("CREATE TABLE rounds(job text,slot timestamp,expected_count int,PRIMARY KEY(job,slot));
        CREATE FUNCTION refresh_snapshot() RETURNS void LANGUAGE plpgsql AS
        'BEGIN REFRESH MATERIALIZED VIEW CONCURRENTLY fund_snapshot; END';
        INSERT INTO trade_calendar VALUES('2026-06-12',true);
        INSERT INTO fund_info(code,name,market,fund_type) SELECT n::text,'sample','SH','ETF' FROM generate_series(510000,512199) n;
        INSERT INTO fund_category SELECT code,'ETF' FROM fund_info;
        INSERT INTO fund_daily(code,trade_date,close,nav,nav_date)
          SELECT code,'2026-06-12',1.21,1,'2026-06-11' FROM fund_info;
        INSERT INTO ingest_point VALUES('lsjz','512199','2026-06-12','2026-06-12 12:10','{}');
        REFRESH MATERIALIZED VIEW fund_snapshot;").execute(&mut *db).await.unwrap();
    let started = Instant::now();
    let pid: i32 = sqlx::query_scalar("SELECT pg_backend_pid()")
        .fetch_one(&mut *db)
        .await
        .unwrap();
    for (hour, ok) in [(12, false), (14, true)] {
        let t = Instant::now();
        let plan = round(hour);
        let codes = universe(&mut db, &plan).await.unwrap();
        let points = collect(&plan, plan.slot, &codes, |_, chunk| {
            Ok(sample(&plan, chunk))
        })
        .unwrap();
        let begin = Instant::now();
        let result = publish(&mut db, &plan, &codes, &points).await;
        println!(
            "published={ok} groups=44 tx_ms={} elapsed_ms={}",
            begin.elapsed().as_millis(),
            t.elapsed().as_millis()
        );
        if ok {
            assert_eq!(result, Ok(true));
            assert_eq!(publish(&mut db, &plan, &codes, &points).await, Ok(false));
        } else {
            assert_eq!(result, Err("out-of-order source or conflicting duplicate"));
        }
        let counts:(i64,i64,i64,i64,i32)=sqlx::query_as("SELECT (SELECT count(*) FROM ingest_point),
            (SELECT count(*) FROM rounds),(SELECT count(*) FROM fund_snapshot WHERE nav=1),
            (SELECT count(*) FROM fund_snapshot WHERE nav=1.1 AND premium_rate=10),pg_backend_pid()")
            .fetch_one(&mut *db).await.unwrap();
        assert_eq!(
            counts,
            if ok {
                (2200, 1, 0, 2200, pid)
            } else {
                (1, 0, 2200, 0, pid)
            }
        );
    }
    sqlx::query("UPDATE fund_info SET name='货币样本' WHERE code>='512176'")
        .execute(&mut *db)
        .await
        .unwrap();
    let cfg = download_plan(2176);
    let codes = universe(&mut db, &cfg.plan).await.unwrap();
    assert!(claim_download(&mut db, &cfg.plan).await.unwrap());
    let (v, _, server) = crate::mock::server().await;
    let mut stats = Progress::default();
    let points = download(&cfg, &v, &codes, &mut stats, || cfg.plan.slot)
        .await
        .unwrap();
    server.abort();
    assert!(publish_inner(
        &mut db,
        &cfg.plan,
        &codes,
        &points,
        Some((&cfg, &stats)),
        || cfg.plan.slot,
        None
    )
    .await
    .unwrap());
    assert!(!claim_download(&mut db, &cfg.plan).await.unwrap());
    let n:i64=sqlx::query_scalar("SELECT count(*) FROM ingest_point p JOIN ingest_download d ON d.job=p.kind AND d.slot=p.observed WHERE d.status='ok' AND d.requests=44 AND d.collected=2176").fetch_one(&mut *db).await.unwrap();
    assert_eq!(n, 2176);
    let mut plan = download_plan(2176).plan;
    plan.slot += chrono::Duration::minutes(5);
    for status in ["timeout", "cancelled", "incomplete", "ok", "blocked"] {
        assert!(claim_download(&mut db, &plan).await.unwrap());
        assert!(claim_download(&mut db, &plan).await.is_err());
        finish_download(&mut db, &plan, &Progress::default(), status)
            .await
            .unwrap();
        let alert:bool=sqlx::query_scalar("SELECT needs_attention FROM ingest_failure_streak WHERE origin='download' AND job='qt'").fetch_one(&mut *db).await.unwrap();
        assert_eq!(alert, status == "incomplete");
        plan.slot += chrono::Duration::minutes(5);
    }
    assert!(claim_download(&mut db, &plan).await.is_err());
    assert_eq!(pool.size(), 1);
    println!(
        "connections=1 checked_out={} two_runs_plus_replay_ms={}",
        pool.size() as usize - pool.num_idle(),
        started.elapsed().as_millis()
    );
    sqlx::raw_sql("RESET search_path; DROP SCHEMA jkc_publish CASCADE;")
        .execute(&mut *db)
        .await
        .unwrap();
    drop(db);
    pool.close().await;
}

fn download_plan(n: usize) -> Download {
    let mut plan = round(10);
    plan.expected_count = n;
    plan.job = Job::Quote;
    plan.inbox = None;
    Download {
        plan,
        request_timeout_secs: 3,
        retries: 1,
    }
}

#[tokio::test]
async fn serial_download_2176() {
    let (v, hits, server) = crate::mock::server().await;
    let cfg = download_plan(2176);
    let codes: Vec<_> = (510000..512176).map(|n| n.to_string()).collect();
    let mut progress = Progress::default();
    let points = download(&cfg, &v, &codes, &mut progress, || cfg.plan.slot)
        .await
        .unwrap();
    assert_eq!(points.len(), 2176);
    assert_eq!(progress.collected, 2176);
    assert_eq!(hits.load(std::sync::atomic::Ordering::SeqCst), 44);
    assert_eq!(progress.requests, 44);
    let mut stale = points;
    stale[0].observed -= chrono::Duration::seconds(360);
    assert_eq!(check_download(&cfg, cfg.plan.slot, &stale), Err("stale"));
    server.abort();
}

#[tokio::test]
async fn serial_retry_coverage_and_budgets() {
    let (v, hits, server) = crate::mock::server().await;
    let mut cfg = download_plan(1);
    let t = cfg.plan.slot;
    let mut stats = Progress::default();
    download(&cfg, &v, &["599994".into()], &mut stats, || t)
        .await
        .unwrap();
    assert_eq!((stats.requests, stats.retries), (2, 1));
    cfg.plan.expected_count = 2;
    assert_eq!(
        download(
            &cfg,
            &v,
            &["599995".into(), "599996".into()],
            &mut Progress::default(),
            || t
        )
        .await,
        Err("incomplete")
    );
    cfg.plan.expected_count = 1;
    assert_eq!(
        download(&cfg, &v, &["599992".into()], &mut Progress::default(), || t).await,
        Err("blocked")
    );
    assert_eq!(hits.load(std::sync::atomic::Ordering::SeqCst), 4);
    assert!(cfg.budget(t + chrono::Duration::seconds(270)).is_err());
    assert!(cfg.budget(t - chrono::Duration::seconds(1)).is_err());
    cfg.plan.job = Job::Nav;
    assert!(cfg.budget(t).is_err());
    cfg.plan.slot = t + chrono::Duration::hours(10);
    let nav = cfg.plan.slot;
    assert_eq!(cfg.budget(nav).unwrap().as_secs(), 1500);
    let p = download(
        &cfg,
        &v,
        &["599991".into()],
        &mut Progress::default(),
        || nav + chrono::Duration::minutes(19),
    )
    .await
    .unwrap();
    assert_eq!(p[0].observed, nav);
    assert_eq!(
        p[0].data["received_at"],
        json!(nav + chrono::Duration::minutes(19))
    );
    cfg.plan.job = Job::Bar;
    cfg.plan.slot = nav + chrono::Duration::minutes(30);
    assert_eq!(cfg.budget(cfg.plan.slot).unwrap().as_secs(), 5100);
    let bars = download(
        &cfg,
        &v,
        &["599991".into()],
        &mut Progress::default(),
        || cfg.plan.slot + chrono::Duration::minutes(46),
    )
    .await
    .unwrap();
    assert_eq!(bars.len(), 1);
    server.abort();
}
