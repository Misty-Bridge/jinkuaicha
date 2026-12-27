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
        expected_count: 2200,
        roster_sha256: None,
        inbox: Some(std::env::temp_dir()),
    }
}

async fn digest(db: &mut PgConnection, n: i32) -> String {
    sqlx::query_scalar("SELECT encode(sha256(convert_to(string_agg(i::text,',' ORDER BY i),'UTF8')),'hex') FROM generate_series(510000,509999+$1) i").bind(n).fetch_one(db).await.unwrap()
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
    for n in [2199, 2200, 2201, LIMIT] {
        plan.expected_count = n;
        plan.validate(plan.slot).unwrap();
    }
    plan.expected_count = LIMIT + 1;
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
    sqlx::raw_sql("CREATE TABLE rounds(job text,slot timestamp,expected_count int,roster_sha256 text,PRIMARY KEY(job,slot));
        CREATE FUNCTION refresh_snapshot() RETURNS void LANGUAGE plpgsql AS
        'BEGIN REFRESH MATERIALIZED VIEW CONCURRENTLY fund_snapshot; END';
        INSERT INTO trade_calendar VALUES('2026-06-12',true);
        INSERT INTO fund_info(code,name,market,fund_type) SELECT n::text,'sample','SH','ETF' FROM generate_series(510000,512199) n;
        INSERT INTO fund_category SELECT code,'ETF' FROM fund_info;
        INSERT INTO fund_daily(code,trade_date,close,nav,nav_date)
          SELECT code,'2026-06-12',1.21,1,'2026-06-11' FROM fund_info;
        INSERT INTO ingest_point VALUES('lsjz','512199','2026-06-12','2026-06-12 12:10','{}');
        REFRESH MATERIALIZED VIEW fund_snapshot;").execute(&mut *db).await.unwrap();
    let template = json!({"enabled":true,"job":"nav","slot":"2026-06-12T12:00:00","expected_count":1,"inbox":std::env::temp_dir()});
    let generated = generate(&mut db, template.clone()).await.unwrap();
    assert_eq!(generated["expected_count"], 2200);
    let original: Plan = serde_json::from_value(generated).unwrap();
    universe(&mut db, &original).await.unwrap();
    sqlx::raw_sql(
        "INSERT INTO fund_info(code,name,market,fund_type) VALUES ('512200','sample','SH','ETF');
        INSERT INTO fund_category VALUES('512200','ETF');",
    )
    .execute(&mut *db)
    .await
    .unwrap();
    let large = generate(&mut db, template).await.unwrap();
    assert_eq!(large["expected_count"], 2201);
    assert!(universe(&mut db, &original).await.is_err());
    sqlx::query("UPDATE fund_info SET name='货币' WHERE code='510000'")
        .execute(&mut *db)
        .await
        .unwrap();
    assert!(universe(&mut db, &original).await.is_err());
    sqlx::raw_sql("UPDATE fund_info SET name='sample' WHERE code='510000'; DELETE FROM fund_category WHERE code='512200';DELETE FROM fund_info WHERE code='512200'").execute(&mut *db).await.unwrap();
    let started = Instant::now();
    let pid: i32 = sqlx::query_scalar("SELECT pg_backend_pid()")
        .fetch_one(&mut *db)
        .await
        .unwrap();
    for (hour, ok) in [(12, false), (14, true)] {
        let t = Instant::now();
        let mut plan = round(hour);
        plan.roster_sha256 = Some(digest(&mut db, 2200).await);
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
    let mut cfg = download_plan(2176);
    cfg.plan.roster_sha256 = Some(digest(&mut db, 2176).await);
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
    plan.roster_sha256 = Some("0".repeat(64));
    assert_eq!(
        claim_download(&mut db, &plan).await,
        Err("published slot or roster conflict")
    );
    plan.slot += chrono::Duration::minutes(5);
    sqlx::query(
        "INSERT INTO ingest_download(job,slot,status,expected) VALUES('qt',$1,'running',2176)",
    )
    .bind(plan.slot - chrono::Duration::minutes(1))
    .execute(&mut *db)
    .await
    .unwrap();
    assert!(sqlx::query_scalar::<_, bool>(
        "SELECT needs_attention FROM ingest_failure_streak WHERE job='qt'"
    )
    .fetch_one(&mut *db)
    .await
    .unwrap());
    for status in ["ok", "timeout", "cancelled", "incomplete", "ok", "blocked"] {
        assert!(claim_download(&mut db, &plan).await.unwrap());
        assert!(claim_download(&mut db, &plan).await.is_err());
        finish_download(&mut db, &plan, &Progress::default(), status)
            .await
            .unwrap();
        let alert:bool=sqlx::query_scalar("SELECT needs_attention FROM ingest_failure_streak WHERE origin='download' AND job='qt'").fetch_one(&mut *db).await.unwrap();
        assert_eq!(alert, matches!(status, "incomplete" | "blocked"));
        plan.slot += chrono::Duration::minutes(5);
    }
    assert!(claim_download(&mut db, &plan).await.is_err());
    assert_eq!(
        sqlx::query_scalar::<_, i64>(
            "SELECT count(*) FROM pg_locks WHERE pid=pg_backend_pid() AND locktype='advisory'"
        )
        .fetch_one(&mut *db)
        .await
        .unwrap(),
        0
    );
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

#[tokio::test]
#[ignore = "isolated local PG, transaction rolls back"]
async fn sparse_close_and_late_nav() {
    let pool = store::single_connection().await.unwrap();
    let mut tx = store::local_transaction(&pool).await.unwrap();
    sqlx::raw_sql("CREATE SCHEMA sparse_close; SET LOCAL search_path=sparse_close;")
        .execute(&mut *tx)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../../market/schema.sql"))
        .execute(&mut *tx)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&mut *tx)
        .await
        .unwrap();
    sqlx::raw_sql(r#"INSERT INTO fund_info(code,name,market)
       SELECT n::text,'sample','SH' FROM generate_series(510000,510002)n;
       INSERT INTO fund_daily(code,trade_date,open,high,low,close,nav,nav_date,volume,amount,data_source,suspension_status,premium_rate)
       VALUES('510000','2026-06-12',1,1.1,.9,1,1,'2026-06-12',0,0,'batch','suspended',0);
       INSERT INTO ingest_point SELECT 'qt',code,'2026-06-12','2026-06-12 15:01','{"price":1.2,"volume":0,"amount":0,"estimated":false}' FROM fund_info;
       INSERT INTO ingest_point SELECT 'lsjz',code,'2026-06-11','2026-06-12 12:00','{"nav":1}' FROM fund_info;
       INSERT INTO ingest_point VALUES('day','510002','2026-06-12','2026-06-12 20:30','{"close":1.3,"volume":2,"amount":260,"estimated":true}');"#).execute(&mut *tx).await.unwrap();
    sqlx::raw_sql(r#"INSERT INTO trade_calendar SELECT (now() AT TIME ZONE 'Asia/Shanghai')::date,true;
        REFRESH MATERIALIZED VIEW fund_snapshot;
        INSERT INTO ingest_point SELECT 'qt','510000',(now() AT TIME ZONE 'Asia/Shanghai')::date,
            now() AT TIME ZONE 'Asia/Shanghai','{"price":1.11,"volume":10,"estimated":true,"amount":1110,"suspension_status":"trading"}'
        ON CONFLICT(kind,code,day) DO UPDATE SET observed=excluded.observed,data=excluded.data;"#).execute(&mut *tx).await.unwrap();
    let live:bool=sqlx::query_scalar("SELECT close=1.11 AND premium_rate=11 AND amount IS NULL FROM ingest_alert_snapshot WHERE code='510000'").fetch_one(&mut *tx).await.unwrap();
    assert!(live);
    sqlx::query("UPDATE ingest_point SET observed=observed-interval '360 seconds' WHERE kind='qt' AND code='510000' AND day=(now() AT TIME ZONE 'Asia/Shanghai')::date").execute(&mut *tx).await.unwrap();
    let stale: bool =
        sqlx::query_scalar("SELECT close=1 FROM ingest_alert_snapshot WHERE code='510000'")
            .fetch_one(&mut *tx)
            .await
            .unwrap();
    assert!(stale);
    let codes = vec![
        "510000".to_string(),
        "510001".to_string(),
        "510002".to_string(),
    ];
    let day = round(12).slot.date();
    for expected in [2, 0] {
        let n = sqlx::query(include_str!("archive.sql"))
            .bind(day)
            .bind(&codes)
            .execute(&mut *tx)
            .await
            .unwrap()
            .rows_affected();
        assert_eq!(n, expected);
    }
    assert_eq!(
        store::archive_coverage(&mut tx, day, &codes).await.unwrap(),
        2
    );
    assert!(store::verify_snapshot(&mut tx, day, &codes).await.is_err());
    sqlx::query("REFRESH MATERIALIZED VIEW fund_snapshot")
        .execute(&mut *tx)
        .await
        .unwrap();
    store::verify_snapshot(&mut tx, day, &codes).await.unwrap();
    let ok:bool=sqlx::query_scalar("SELECT bool_and(CASE code
      WHEN '510000' THEN close=1 AND open=1 AND high=1.1 AND low=.9 AND nav_date=trade_date AND suspension_status='suspended'
      WHEN '510001' THEN close=1.2 AND amount=0 AND suspension_status='unknown'
      ELSE close=1.3 AND amount IS NULL AND suspension_status='trading' END IS TRUE) FROM fund_daily")
      .fetch_one(&mut *tx).await.unwrap();
    assert!(ok);
    sqlx::raw_sql(r#"INSERT INTO fund_daily(code,trade_date,close,nav,nav_date)
      SELECT '510001',date '2026-06-12'+i,1.2,1,'2026-06-11' FROM generate_series(3,5)i;
      INSERT INTO ingest_point VALUES('lsjz','510001','2026-06-12','2026-06-12 16:00','{"nav":1.2,"purchase_status":"open","redeem_status":"open"}');"#).execute(&mut *tx).await.unwrap();
    store::sync_nav(&mut tx, &codes[1..2], round(16).slot)
        .await
        .unwrap();
    let fixed:i64=sqlx::query_scalar("SELECT count(*) FROM fund_daily WHERE code='510001' AND nav_date='2026-06-12' AND premium_rate=0").fetch_one(&mut *tx).await.unwrap();
    assert_eq!(fixed, 4);
    tx.rollback().await.unwrap();
}
