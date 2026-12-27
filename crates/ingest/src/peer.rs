//! One explicit, complete publication on the dedicated market database.
//! --peer-fetch adds separately gated, fixed suppliers. No scheduler or automatic DDL.
use crate::{store, vendor, worker, Frame, Job, Point};
use chrono::{NaiveDate, NaiveDateTime, Timelike};
use sqlx::{Connection, PgConnection};
use std::{
    collections::BTreeSet,
    path::PathBuf,
    time::{Duration, Instant},
};

type Result<T> = std::result::Result<T, &'static str>;
const DB: &str = "market database unavailable or insufficient privileges";
const LIMIT: usize = 8192;
const WIDTH: usize = 50;

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct Plan {
    enabled: bool,
    job: Job,
    slot: NaiveDateTime,
    expected_count: usize,
    roster_sha256: Option<String>,
    inbox: Option<PathBuf>,
}
impl Plan {
    fn validate(&self, now: NaiveDateTime) -> Result<()> {
        self.validate_slot(now)?;
        if self.job != Job::Archive && !self.inbox.as_ref().is_some_and(|p| p.is_absolute()) {
            return Err("invalid inbox");
        }
        Ok(())
    }
    fn validate_slot(&self, now: NaiveDateTime) -> Result<()> {
        let t = self.slot;
        let hm = t.hour() * 100 + t.minute();
        let due = match self.job {
            Job::Quote => true,
            Job::Nav => t.hour().is_multiple_of(2) && t.minute() == 0,
            Job::Bar => hm == 2030,
            Job::Archive => hm == 830,
            _ => false,
        };
        let ttl = if self.job == Job::Quote { 300 } else { 7200 };
        if !self.enabled
            || !(1..=LIMIT).contains(&self.expected_count)
            || !due
            || worker::slot(t) != t
            || !(0..ttl).contains(&(now - t).num_seconds())
            || now < t
        {
            return Err("disabled, stale or invalid peer plan");
        }
        Ok(())
    }
    fn target(&self) -> Result<NaiveDate> {
        let day = self.slot.date();
        if self.job == Job::Archive {
            day.pred_opt().ok_or("invalid archive date")
        } else {
            Ok(day)
        }
    }
    fn read(&self, batch: usize) -> Result<Frame> {
        let path = self.inbox.as_ref().ok_or("inbox required")?.join(format!(
            "{}-{}-{batch:04}.json",
            self.slot.format("%Y%m%d%H%M"),
            self.job.name()
        ));
        worker::read_json(path, 1024 * 1024).map_err(|_| "peer input unavailable")
    }
}

#[cfg(target_os = "linux")]
async fn connect_to(database: &'static str) -> Result<PgConnection> {
    use sqlx::postgres::{PgConnectOptions, PgSslMode};
    use std::os::unix::fs::{FileTypeExt, MetadataExt};
    // Reject ambient libpq settings before even constructing PgConnectOptions.
    if std::env::vars_os().any(|(k, _)| {
        k.to_string_lossy().starts_with("PG")
            || k == "DATABASE_URL"
            || k == "JKC_INGEST_DATABASE_URL"
    }) {
        return Err("unexpected database settings");
    }
    let user = std::process::Command::new("/usr/bin/id")
        .arg("-un")
        .env_clear()
        .output()
        .map_err(|_| DB)?;
    if !user.status.success() || user.stdout != b"jkc_ingest\n" {
        return Err("wrong worker identity");
    }
    let dir = "/run/jkc-identity";
    let meta = std::fs::symlink_metadata(dir).map_err(|_| DB)?;
    let sock = std::fs::symlink_metadata(format!("{dir}/.s.PGSQL.55439")).map_err(|_| DB)?;
    if !meta.is_dir()
        || meta.mode() & 0o027 != 0
        || !sock.file_type().is_socket()
        || sock.mode() & 7 != 0
    {
        return Err("unsafe private socket");
    }
    let opts = PgConnectOptions::new_without_pgpass()
        .socket(dir)
        .port(55439)
        .username("jkc_ingest")
        .database(database)
        .ssl_mode(PgSslMode::Disable)
        .application_name("jkc-ingest-peer")
        .options([
            ("search_path", "pg_catalog,public,pg_temp"),
            ("statement_timeout", "20000"),
            ("lock_timeout", "1000"),
            ("work_mem", "4MB"),
            ("max_parallel_workers_per_gather", "0"),
            ("idle_in_transaction_session_timeout", "15000"),
        ]);
    let mut db = PgConnection::connect_with(&opts).await.map_err(|_| DB)?;
    let ok:bool=sqlx::query_scalar("SELECT inet_server_addr() IS NULL AND inet_client_addr() IS NULL
        AND current_database()=$1 AND current_user='jkc_ingest' AND session_user=current_user
        AND current_setting('port')='55439' AND current_setting('server_version_num')::int BETWEEN 140000 AND 149999
        AND NOT has_database_privilege(current_database(),'CREATE')
        AND NOT has_database_privilege(current_database(),'TEMP')
        AND NOT has_schema_privilege('public','CREATE') AND NOT has_schema_privilege('jkc_publish','CREATE')
        AND NOT EXISTS(SELECT FROM pg_auth_members WHERE member=r.oid)
        AND NOT EXISTS(SELECT FROM pg_database WHERE datname=current_database() AND datdba=r.oid)
        AND NOT EXISTS(SELECT FROM pg_class WHERE relowner=r.oid AND relnamespace IN ('public'::regnamespace,'jkc_publish'::regnamespace))
        AND NOT(rolsuper OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls OR rolinherit)
        AND rolconnlimit=1 AND has_function_privilege('jkc_publish.refresh_snapshot()','EXECUTE')
        FROM pg_roles r WHERE rolname=current_user").bind(database).fetch_one(&mut db).await.map_err(|_|DB)?;
    if !ok {
        return Err("peer isolation check failed");
    }
    Ok(db)
}
#[cfg(not(target_os = "linux"))]
async fn connect_to(database: &'static str) -> Result<PgConnection> {
    let _ = database;
    Err("Linux peer socket required")
}

async fn roster(db: &mut PgConnection, plan: &Plan) -> Result<(Vec<String>, String)> {
    let open: bool =
        sqlx::query_scalar("SELECT is_trading FROM trade_calendar WHERE trade_date=$1")
            .bind(plan.target()?)
            .fetch_one(&mut *db)
            .await
            .map_err(|_| "calendar missing")?;
    if !open && plan.job != Job::Nav {
        return Err("not a trading day");
    }
    let codes:Vec<String>=sqlx::query_scalar("SELECT DISTINCT f.code FROM fund_info f JOIN fund_category c USING(code)
        WHERE c.category IN ('LOF','ETF') AND f.name NOT LIKE '%货币%' AND coalesce(f.fund_type,'') NOT LIKE '货币%'
        AND (f.listing_date IS NULL OR f.listing_date<=$1) ORDER BY f.code LIMIT $2").bind(plan.target()?).bind((LIMIT+1) as i64).fetch_all(&mut *db).await.map_err(|_|DB)?;
    let digest: String = sqlx::query_scalar(
        "SELECT encode(sha256(convert_to(array_to_string($1::text[],','),'UTF8')),'hex')",
    )
    .bind(&codes)
    .fetch_one(&mut *db)
    .await
    .map_err(|_| DB)?;
    if !(1..=LIMIT).contains(&codes.len())
        || !codes
            .iter()
            .all(|c| crate::valid(c) && c.starts_with(['1', '5']))
    {
        return Err("eligible universe differs from plan");
    }
    Ok((codes, digest))
}

async fn universe(db: &mut PgConnection, plan: &Plan) -> Result<Vec<String>> {
    let (codes, digest) = roster(db, plan).await?;
    if plan.roster_sha256.as_ref() != Some(&digest) || codes.len() != plan.expected_count {
        return Err("eligible universe differs from plan; regenerate and review");
    }
    Ok(codes)
}

async fn generate(
    db: &mut PgConnection,
    mut input: serde_json::Value,
) -> Result<serde_json::Value> {
    let fetch = input.get("plan").is_some();
    let obj = if fetch {
        &mut input["plan"]
    } else {
        &mut input
    };
    let map = obj.as_object_mut().ok_or("invalid plan")?;
    map.insert("expected_count".into(), 1.into());
    map.remove("roster_sha256");
    let plan: Plan = serde_json::from_value(obj.clone()).map_err(|_| "invalid plan")?;
    plan.validate_slot(plan.slot)?;
    let (codes, digest) = roster(db, &plan).await?;
    obj["expected_count"] = codes.len().into();
    obj["roster_sha256"] = digest.into();
    if fetch {
        let cfg: Download =
            serde_json::from_value(input.clone()).map_err(|_| "invalid download")?;
        cfg.budget(plan.slot)?;
    } else {
        plan.validate(plan.slot)?;
    }
    Ok(input)
}

/// No downloads or writes. Only the normalized public plan goes to stdout.
pub async fn plan_once(path: PathBuf) -> Result<()> {
    if std::env::var("JKC_INGEST_PEER").as_deref() != Ok("1") {
        return Err("peer disabled");
    }
    let input = worker::read_json(path, 16384).map_err(|_| "invalid template")?;
    let mut db = connect_to("jkc_market").await?;
    sqlx::query("SET default_transaction_read_only=on")
        .execute(&mut db)
        .await
        .map_err(|_| DB)?;
    let value = generate(&mut db, input).await?;
    let encoded = value.to_string();
    if encoded.len() >= 16384 {
        return Err("plan too large");
    }
    println!("{encoded}");
    Ok(())
}

fn collect(
    plan: &Plan,
    now: NaiveDateTime,
    codes: &[String],
    mut load: impl FnMut(usize, &[String]) -> Result<Frame>,
) -> Result<Vec<Point>> {
    let mut all = Vec::with_capacity(codes.len());
    if plan.job == Job::Archive {
        return Ok(all);
    }
    for (n, chunk) in codes.chunks(WIDTH).enumerate() {
        let mut f = load(n, chunk)?;
        if f.beijing() < plan.slot
            || f.beijing() > now
            || (plan.job == Job::Quote && worker::slot(f.beijing()) != plan.slot)
        {
            return Err("wrong source slot");
        }
        f.codes = chunk.iter().cloned().collect();
        f.trading_days = BTreeSet::from([plan.slot.date()]);
        if plan.job == Job::Bar {
            // Peer close only. Never publish additional dates from historical arrays.
            for row in f.bars["data"]
                .as_object_mut()
                .ok_or("invalid bars")?
                .values_mut()
            {
                let day = row["day"].as_array_mut().ok_or("invalid bar type")?;
                day.retain(|v| {
                    v[0].as_str().and_then(|s| s.parse::<NaiveDate>().ok())
                        == Some(plan.slot.date())
                });
            }
        }
        vendor::validate_fresh(&f, plan.job, chunk).map_err(|_| "stale or invalid data")?;
        // The fetch can take many five-minute slots. Validate per response before
        // using the logical schedule slot for the existing NAV/day parsers.
        let received = f.beijing();
        if plan.job != Job::Quote {
            f.at = plan
                .slot
                .and_local_timezone(chrono::FixedOffset::east_opt(28800).unwrap())
                .unwrap();
        }
        let batch = f.collect_for(Some(plan.job));
        if !batch.failed.is_empty() || batch.rejected != 0 || batch.points.len() != chunk.len() {
            return Err("partial publication rejected");
        }
        for mut p in batch.points {
            if plan.job == Job::Quote && (now - p.observed).num_seconds() >= 360 {
                return Err("expired quote");
            }
            p.data["received_at"] = serde_json::json!(received);
            if plan.job == Job::Nav || plan.job == Job::Bar {
                p.observed = plan.slot;
            }
            all.push(p)
        }
    }
    Ok(all)
}

async fn publish(
    db: &mut PgConnection,
    plan: &Plan,
    codes: &[String],
    points: &[Point],
) -> Result<bool> {
    publish_inner(db, plan, codes, points, None, worker::now, None).await
}
async fn publish_inner(
    db: &mut PgConnection,
    plan: &Plan,
    codes: &[String],
    points: &[Point],
    download: Option<(&Download, &Progress)>,
    clock: impl Fn() -> NaiveDateTime,
    replay: Option<&Replay>,
) -> Result<bool> {
    let mut tx = db.begin().await.map_err(|_| DB)?;
    sqlx::raw_sql(
        "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ; SELECT pg_advisory_xact_lock(707);",
    )
    .execute(&mut *tx)
    .await
    .map_err(|_| DB)?;
    let checked = if let Some(r) = replay {
        replay_codes(&mut tx, r).await?
    } else {
        universe(&mut tx, plan).await?
    };
    if checked != codes {
        return Err("universe changed");
    }
    let newer: bool = sqlx::query_scalar(
        "SELECT EXISTS(SELECT FROM jkc_publish.rounds WHERE job=$1 AND slot>$2)",
    )
    .bind(plan.job.name())
    .bind(plan.slot)
    .fetch_one(&mut *tx)
    .await
    .map_err(|_| DB)?;
    if newer {
        return Err("older than published slot");
    }
    let claim=sqlx::query("INSERT INTO jkc_publish.rounds(job,slot,expected_count,roster_sha256)
        VALUES($1,$2,$3,encode(sha256(convert_to(array_to_string($4::text[],','),'UTF8')),'hex')) ON CONFLICT DO NOTHING")
        .bind(plan.job.name()).bind(plan.slot).bind(codes.len() as i32).bind(codes).execute(&mut *tx).await.map_err(|_|DB)?;
    if claim.rows_affected() == 0 && replay.is_none() {
        same_receipt(&mut tx, plan).await?;
    }
    if let Some(r) = replay {
        let inserted = claim.rows_affected() == 1;
        let payload = sqlx::types::Json((codes, points));
        let ok:bool=sqlx::query_scalar("WITH rec AS (
             INSERT INTO jkc_publish.replay_receipts(job,slot,source_ref,as_of,normalized_sha256)
             SELECT $1,$2,$3,$4,sha256(convert_to($5::jsonb::text,'UTF8')) WHERE $6
             RETURNING 1)
            SELECT EXISTS(SELECT FROM rec) OR EXISTS(SELECT FROM jkc_publish.replay_receipts
             WHERE job=$1 AND slot=$2 AND source_ref=$3 AND as_of=$4 AND normalized_sha256=sha256(convert_to($5::jsonb::text,'UTF8')))")
            .bind(plan.job.name()).bind(plan.slot).bind(&r.source_ref).bind(r.as_of).bind(payload).bind(inserted)
            .fetch_one(&mut *tx).await.map_err(|_|DB)?;
        if !ok {
            return Err("replay conflicts with receipt");
        }
    }
    if claim.rows_affected() == 0 {
        if download.is_some() {
            return Err("publication already recorded");
        }
        tx.rollback().await.map_err(|_| DB)?;
        return Ok(false);
    }
    if plan.job != Job::Archive
        && (points.len() != codes.len()
            || points
                .iter()
                .zip(codes)
                .any(|(p, c)| p.code != *c || p.kind != plan.job.name()))
    {
        return Err("incomplete coverage");
    }
    for group in points.chunks(WIDTH) {
        let rows = sqlx::types::Json(group);
        if plan.job == Job::Nav {
            let old:bool=sqlx::query_scalar("SELECT EXISTS(SELECT FROM jsonb_to_recordset($1) x(code text,day date)
                JOIN LATERAL(SELECT 1 FROM fund_daily WHERE code=x.code AND nav_date>x.day LIMIT 1) d ON true)")
                .bind(rows).fetch_one(&mut *tx).await.map_err(|_|DB)?;
            if old {
                return Err("stale base");
            }
        }
        let n = sqlx::query(store::UPSERT_POINTS)
            .bind(rows)
            .execute(&mut *tx)
            .await
            .map_err(|_| DB)?
            .rows_affected();
        if n as usize != group.len() {
            let same:bool=sqlx::query_scalar("SELECT bool_and(p.observed=x.observed AND p.data=x.data)
                FROM jsonb_to_recordset($1) x(kind text,code text,day date,observed timestamp,data jsonb)
                JOIN ingest_point p USING(kind,code,day)").bind(rows).fetch_one(&mut *tx).await.map_err(|_|DB)?;
            if !same {
                return Err("out-of-order source or conflicting duplicate");
            }
        }
    }
    if plan.job == Job::Nav {
        store::sync_nav(&mut tx, codes, plan.slot)
            .await
            .map_err(|_| DB)?;
    }
    if plan.job == Job::Archive {
        let target = plan.target()?;
        for chunk in codes.chunks(WIDTH) {
            sqlx::query(include_str!("archive.sql"))
                .bind(target)
                .bind(chunk)
                .execute(&mut *tx)
                .await
                .map_err(|_| DB)?;
        }
        let complete = store::archive_coverage(&mut tx, target, codes)
            .await
            .map_err(|_| DB)?;
        if complete as usize != codes.len() {
            return Err("archive incomplete");
        }
    }
    if matches!(plan.job, Job::Archive | Job::Nav) {
        sqlx::query("SELECT jkc_publish.refresh_snapshot()")
            .execute(&mut *tx)
            .await
            .map_err(|_| DB)?;
    }
    if plan.job == Job::Archive {
        store::verify_snapshot(&mut tx, plan.target()?, codes)
            .await
            .map_err(|_| "snapshot verification failed")?;
    }
    if let Some((cfg, stats)) = download {
        check_download(cfg, clock(), points)?;
        finish_download(&mut tx, plan, stats, "ok").await?;
    }
    if replay.is_some_and(|r| !r.keep) {
        tx.rollback().await.map_err(|_| DB)?;
        return Ok(false);
    }
    tx.commit().await.map_err(|_| DB)?;
    Ok(true)
}

pub async fn run(path: PathBuf) -> Result<()> {
    if std::env::var("JKC_INGEST_PEER").as_deref() != Ok("1") {
        return Err("peer disabled");
    }
    let plan: Plan = worker::read_json(path, 16384).map_err(|_| "invalid peer plan")?;
    plan.validate(worker::now())?;
    let task = async {
        let start = Instant::now();
        let mut db = connect_to("jkc_market").await?;
        let codes = universe(&mut db, &plan).await?;
        let data = collect(&plan, worker::now(), &codes, |n, _| plan.read(n))?;
        plan.validate(worker::now())?;
        let tx = Instant::now();
        let published = publish(&mut db, &plan, &codes, &data).await?;
        let held = tx.elapsed();
        db.close().await.map_err(|_| DB)?;
        println!(
            "codes={} groups={} connections=1 published={} transaction_ms={} elapsed_ms={}",
            codes.len(),
            codes.len().div_ceil(WIDTH),
            published,
            held.as_millis(),
            start.elapsed().as_millis()
        );
        Ok(())
    };
    tokio::select! {
        _=worker::shutdown()=>Err("interrupted; check publication receipt"),
        result=tokio::time::timeout(Duration::from_secs(60),task)=>result.unwrap_or(Err("round timed out; check publication receipt"))
    }
}

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct Download {
    plan: Plan,
    request_timeout_secs: u64,
    retries: u8,
}
impl Download {
    fn budget(&self, now: NaiveDateTime) -> Result<Duration> {
        let p = &self.plan;
        p.validate_slot(now)?;
        if p.inbox.is_some() || self.retries > 2 || !(1..=15).contains(&self.request_timeout_secs) {
            return Err("invalid download settings");
        }
        let hm = p.slot.hour() * 100 + p.slot.minute();
        let seconds = match p.job {
            Job::Quote if (930..=1130).contains(&hm) || (1300..=1500).contains(&hm) => 270,
            Job::Nav if matches!(hm, 800 | 1200 | 2000) => 1500,
            Job::Nav if matches!(hm, 0 | 200 | 400 | 600 | 1600 | 1800 | 2200) => 3300,
            Job::Bar => 5100,
            _ => return Err("outside download window"),
        };
        let left = seconds - (now - p.slot).num_seconds();
        if left <= 0 {
            return Err("download window expired");
        }
        Ok(Duration::from_secs(left as u64))
    }
}

#[derive(Default)]
struct Progress {
    requests: i32,
    retries: i32,
    collected: i32,
}

async fn download(
    cfg: &Download,
    client: &vendor::Vendor,
    codes: &[String],
    progress: &mut Progress,
    clock: impl Fn() -> NaiveDateTime,
) -> Result<Vec<Point>> {
    let plan = &cfg.plan;
    if codes.len() != plan.expected_count || !codes.windows(2).all(|w| w[0] < w[1]) {
        return Err("incomplete");
    }
    let width = if plan.job == Job::Quote { WIDTH } else { 1 };
    let mut out = Vec::with_capacity(codes.len());
    for part in codes.chunks(width) {
        let mut retry = 0;
        let mut frame = loop {
            if progress.requests > 0 {
                #[cfg(not(test))]
                tokio::time::sleep(Duration::from_millis(if retry > 0 {
                    5000 * retry as u64
                } else if plan.job == Job::Quote {
                    1000
                } else {
                    250
                }))
                .await;
            }
            let now = clock();
            cfg.budget(now).map_err(|_| "timeout")?;
            progress.requests += 1;
            match client.fetch(plan.job, part, now).await {
                Ok(f) => break f,
                Err(vendor::Fault::Transport) if retry < cfg.retries => {
                    retry += 1;
                    progress.retries += 1;
                }
                Err(e) => return Err(e.tag()),
            }
        };
        let received = clock();
        cfg.budget(received).map_err(|_| "timeout")?;
        frame.at = received
            .and_local_timezone(chrono::FixedOffset::east_opt(28800).unwrap())
            .unwrap();
        if plan.job == Job::Quote && frame.quotes.len() != part.len() {
            return Err("incomplete");
        }
        let mut once = Some(frame);
        let group = collect(plan, received, part, |_, _| once.take().ok_or("invalid")).map_err(
            |e| match e {
                "expired quote" | "stale or invalid data" => "stale",
                _ => "incomplete",
            },
        )?;
        if group.len() != part.len() || !group.iter().zip(part).all(|(p, c)| p.code == *c) {
            return Err("incomplete");
        }
        progress.collected += group.len() as i32;
        out.extend(group);
    }
    check_download(cfg, clock(), &out)?;
    Ok(out)
}

fn check_download(cfg: &Download, now: NaiveDateTime, data: &[Point]) -> Result<()> {
    cfg.budget(now).map_err(|_| "timeout")?;
    if data.len() != cfg.plan.expected_count {
        return Err("incomplete");
    }
    if cfg.plan.job == Job::Quote
        && data
            .iter()
            .any(|p| p.observed > now || (now - p.observed).num_seconds() >= 360)
    {
        return Err("stale");
    }
    Ok(())
}

async fn same_receipt(db: &mut PgConnection, p: &Plan) -> Result<()> {
    let same: bool = sqlx::query_scalar(
        "SELECT EXISTS(SELECT FROM jkc_publish.rounds
        WHERE job=$1 AND slot=$2 AND expected_count=$3 AND roster_sha256=$4)",
    )
    .bind(p.job.name())
    .bind(p.slot)
    .bind(p.expected_count as i32)
    .bind(&p.roster_sha256)
    .fetch_one(db)
    .await
    .map_err(|_| DB)?;
    if !same {
        return Err("published slot or roster conflict");
    }
    Ok(())
}

async fn claim_download(db: &mut PgConnection, p: &Plan) -> Result<bool> {
    // Serialize only the claim. The durable receipt fences subsequent attempts.
    let mut tx = db.begin().await.map_err(|_| DB)?;
    let locked: bool = sqlx::query_scalar("SELECT pg_try_advisory_xact_lock(707,hashtext($1))")
        .bind(p.job.name())
        .fetch_one(&mut *tx)
        .await
        .map_err(|_| DB)?;
    if !locked {
        return Err("download busy");
    }
    sqlx::query("UPDATE ingest_download SET status='timeout', finished_at=clock_timestamp()
        WHERE job=$1 AND slot<$2 AND status='running' AND clock_timestamp()>=(slot AT TIME ZONE 'Asia/Shanghai')+
        CASE job WHEN 'qt' THEN interval '5 minutes' WHEN 'day' THEN interval '86 minutes' ELSE interval '56 minutes' END")
        .bind(p.job.name()).bind(p.slot).execute(&mut *tx).await.map_err(|_|DB)?;
    if sqlx::query_scalar::<_, bool>(
        "SELECT EXISTS(SELECT FROM jkc_publish.rounds WHERE job=$1 AND slot>=$2)",
    )
    .bind(p.job.name())
    .bind(p.slot)
    .fetch_one(&mut *tx)
    .await
    .map_err(|_| DB)?
    {
        same_receipt(&mut tx, p).await?;
        tx.commit().await.map_err(|_| DB)?;
        return Ok(false);
    }
    // A blocked provider or an uncertain previous interruption needs operator review.
    let n=sqlx::query("INSERT INTO ingest_download(job,slot,status,expected)
        SELECT $1,$2,'running',$3 WHERE NOT EXISTS(
            SELECT FROM ingest_download WHERE job=$1 AND (status IN ('running','blocked') OR slot>=$2))
        ON CONFLICT DO NOTHING")
        .bind(p.job.name()).bind(p.slot).bind(p.expected_count as i32)
        .execute(&mut *tx).await.map_err(|_|DB)?.rows_affected();
    if n != 1 {
        return Err("download already attempted or supplier paused");
    }
    tx.commit().await.map_err(|_| DB)?;
    Ok(true)
}

async fn finish_download(
    db: &mut PgConnection,
    p: &Plan,
    s: &Progress,
    status: &str,
) -> Result<()> {
    let n=sqlx::query("UPDATE ingest_download SET status=$3,collected=$4,requests=$5,retries=$6,finished_at=clock_timestamp()
        WHERE job=$1 AND slot=$2 AND status='running'")
        .bind(p.job.name()).bind(p.slot).bind(status).bind(s.collected).bind(s.requests).bind(s.retries)
        .execute(db).await.map_err(|_|DB)?.rows_affected();
    if n != 1 {
        return Err("download receipt unavailable");
    }
    Ok(())
}

pub async fn fetch_once(path: PathBuf) -> Result<()> {
    for flag in ["JKC_INGEST_PEER", "JKC_INGEST_HTTP", "JKC_INGEST_ENABLED"] {
        if std::env::var(flag).as_deref() != Ok("1") {
            return Err("download disabled");
        }
    }
    let cfg: Download = worker::read_json(path, 16384).map_err(|_| "invalid download plan")?;
    cfg.budget(worker::now())?;
    let client = vendor::Vendor::new(cfg.request_timeout_secs).map_err(|_| "client unavailable")?;
    let mut db = tokio::time::timeout(Duration::from_secs(10), connect_to("jkc_market"))
        .await
        .map_err(|_| DB)??;
    let p = &cfg.plan;
    let codes = universe(&mut db, p).await?;
    if !claim_download(&mut db, p).await? {
        return Ok(());
    }
    let mut stats = Progress::default();
    let result = async {
        let remaining = cfg.budget(worker::now()).map_err(|_| "timeout")?;
        let points = tokio::time::timeout(
            remaining,
            download(&cfg, &client, &codes, &mut stats, worker::now),
        )
        .await
        .map_err(|_| "timeout")??;
        let remaining = cfg.budget(worker::now()).map_err(|_| "timeout")?;
        check_download(&cfg, worker::now(), &points)?;
        tokio::time::timeout(
            remaining.min(Duration::from_secs(60)),
            publish_inner(
                &mut db,
                p,
                &codes,
                &points,
                Some((&cfg, &stats)),
                worker::now,
                None,
            ),
        )
        .await
        .map_err(|_| "timeout")?
        .map_err(|_| "database_error")?;
        Ok(())
    };
    let outcome = tokio::select! {
        biased;
        _=worker::shutdown()=>Err("cancelled"),
        done=result=>done
    };
    if let Err(status) = outcome {
        tokio::time::timeout(
            Duration::from_secs(3),
            finish_download(&mut db, p, &stats, status),
        )
        .await
        .map_err(|_| DB)??;
    }
    println!(
        "job={} requests={} retries={} collected={} expected={}",
        p.job.name(),
        stats.requests,
        stats.retries,
        stats.collected,
        codes.len()
    );
    outcome
}

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct Replay {
    plan: Plan,
    source_ref: String,
    as_of: NaiveDateTime,
    #[serde(default)]
    keep: bool,
}
async fn replay_codes(db: &mut PgConnection, r: &Replay) -> Result<Vec<String>> {
    let p = &r.plan;
    let target = p.target()?;
    let approved:bool=sqlx::query_scalar("SELECT EXISTS(
        SELECT FROM jkc_publish.replay_slots s
        JOIN trade_calendar c ON c.trade_date=$6
        JOIN trade_calendar u ON u.trade_date=s.slot::date
        WHERE job=$1 AND slot=$2 AND source_ref=$3 AND as_of=$4 AND expected_count=$5
           AND (c.is_trading OR job='lsjz'))
        AND NOT EXISTS(SELECT FROM jkc_publish.replay_receipts WHERE as_of>$4)
        AND NOT EXISTS(SELECT FROM jkc_publish.replay_slots s
            WHERE s.as_of<$4 AND NOT EXISTS(SELECT FROM jkc_publish.replay_receipts a WHERE a.slot=s.slot AND a.job=s.job))")
        .bind(p.job.name()).bind(p.slot).bind(&r.source_ref).bind(r.as_of)
        .bind(p.expected_count as i32).bind(target).fetch_one(&mut *db).await.map_err(|_|DB)?;
    if !approved {
        return Err("unapproved replay, calendar gap or out-of-order cycle");
    }
    let codes: Vec<String> = sqlx::query_scalar(
        "SELECT r.code FROM jkc_publish.replay_roster r
        JOIN fund_info f USING(code)
        WHERE r.first_day<=$1 AND (r.delisted_on IS NULL OR r.delisted_on>$1)
        AND (f.listing_date IS NULL OR f.listing_date<=$1)
        AND f.name NOT LIKE '%货币%' AND coalesce(f.fund_type,'') NOT LIKE '货币%'
        AND EXISTS(SELECT FROM fund_category c WHERE c.code=f.code AND c.category IN ('LOF','ETF'))
        AND ((f.market='SH' AND f.code LIKE '5%') OR (f.market='SZ' AND f.code LIKE '1%'))
        ORDER BY r.code LIMIT $2",
    )
    .bind(target)
    .bind((LIMIT + 1) as i64)
    .fetch_all(&mut *db)
    .await
    .map_err(|_| DB)?;
    if codes.len() != p.expected_count || !codes.iter().all(|c| crate::valid(c)) {
        return Err("replay coverage mismatch");
    }
    if p.job == Job::Archive {
        let ready:i64=sqlx::query_scalar("SELECT count(*) FROM unnest($1::text[]) c(code)
          WHERE EXISTS(SELECT FROM ingest_point b WHERE b.code=c.code AND b.day=$2 AND b.data ? 'replay_ref'
            AND (b.kind='day' OR (b.kind='qt' AND b.observed::time>=time '15:00')))
          AND EXISTS(SELECT FROM ingest_point n WHERE n.kind='lsjz' AND n.code=c.code
             AND n.day BETWEEN $2::date-14 AND $2 AND n.data ? 'replay_ref')")
            .bind(&codes).bind(target).fetch_one(db).await.map_err(|_|DB)?;
        if ready as usize != codes.len() {
            return Err("replay close or nav unavailable");
        }
    }
    Ok(codes)
}

/// No clock override for the service. A separate peer database and read-only
/// administrator manifest are mandatory for historical input.
pub async fn replay_once(path: PathBuf) -> Result<()> {
    if std::env::var("JKC_INGEST_REPLAY").as_deref() != Ok("1")
        || ["JKC_INGEST_HTTP", "JKC_INGEST_ENABLED", "JKC_INGEST_PEER"]
            .iter()
            .any(|k| std::env::var_os(k).is_some())
    {
        return Err("isolated replay disabled");
    }
    let r: Replay = worker::read_json(path, 16384).map_err(|_| "invalid replay")?;
    let p = &r.plan;
    p.validate(r.as_of)?;
    if r.as_of > worker::now() || (p.job == Job::Archive && p.inbox.is_some()) {
        return Err("invalid replay time or inbox");
    }
    let task = async {
        let mut db = connect_to("jkc_market_replay").await?;
        let codes = replay_codes(&mut db, &r).await?;
        let mut points = collect(p, r.as_of, &codes, |n, chunk| {
            let f = p.read(n)?;
            if p.job == Job::Quote && f.quotes.len() != chunk.len() {
                return Err("missing or duplicate quote");
            }
            Ok(f)
        })?;
        for row in &mut points {
            row.data["replay_ref"] = serde_json::json!(&r.source_ref);
        }
        let changed =
            publish_inner(&mut db, p, &codes, &points, None, worker::now, Some(&r)).await?;
        db.close().await.map_err(|_| DB)?;
        println!(
            "job={} count={} keep={} committed_new={}",
            p.job.name(),
            codes.len(),
            r.keep,
            changed
        );
        Ok(())
    };
    tokio::select! {
        _=worker::shutdown()=>Err("replay interrupted; inspect receipts"),
        result=tokio::time::timeout(Duration::from_secs(60),task)=>result.unwrap_or(Err("replay timed out; inspect receipts"))
    }
}

#[cfg(test)]
#[path = "peer_tests.rs"]
mod tests;
