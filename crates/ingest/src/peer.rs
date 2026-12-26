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
const LIMIT: usize = 2200;
const WIDTH: usize = 50;

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct Plan {
    enabled: bool,
    job: Job,
    slot: NaiveDateTime,
    expected_count: usize,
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
async fn connect() -> Result<PgConnection> {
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
        .database("jkc_market")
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
        AND current_database()='jkc_market' AND current_user='jkc_ingest' AND session_user=current_user
        AND current_setting('port')='55439' AND current_setting('server_version_num')::int BETWEEN 140000 AND 149999
        AND NOT has_database_privilege(current_database(),'CREATE')
        AND NOT has_database_privilege(current_database(),'TEMP')
        AND NOT has_schema_privilege('public','CREATE') AND NOT has_schema_privilege('jkc_publish','CREATE')
        AND NOT EXISTS(SELECT FROM pg_auth_members WHERE member=r.oid)
        AND NOT EXISTS(SELECT FROM pg_database WHERE datname=current_database() AND datdba=r.oid)
        AND NOT EXISTS(SELECT FROM pg_class WHERE relowner=r.oid AND relnamespace IN ('public'::regnamespace,'jkc_publish'::regnamespace))
        AND NOT(rolsuper OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls OR rolinherit)
        AND rolconnlimit=1 AND has_function_privilege('jkc_publish.refresh_snapshot()','EXECUTE')
        FROM pg_roles r WHERE rolname=current_user").fetch_one(&mut db).await.map_err(|_|DB)?;
    if !ok {
        return Err("peer isolation check failed");
    }
    Ok(db)
}
#[cfg(not(target_os = "linux"))]
async fn connect() -> Result<PgConnection> {
    Err("Linux peer socket required")
}

async fn universe(db: &mut PgConnection, plan: &Plan) -> Result<Vec<String>> {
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
        ORDER BY f.code LIMIT 2201").fetch_all(&mut *db).await.map_err(|_|DB)?;
    if codes.len() != plan.expected_count
        || !codes
            .iter()
            .all(|c| crate::valid(c) && c.starts_with(['1', '5']))
    {
        return Err("eligible universe differs from plan");
    }
    Ok(codes)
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
            if plan.job == Job::Nav || plan.job == Job::Bar {
                p.data["received_at"] = serde_json::json!(received);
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
    publish_inner(db, plan, codes, points, None, worker::now).await
}
async fn publish_inner(
    db: &mut PgConnection,
    plan: &Plan,
    codes: &[String],
    points: &[Point],
    download: Option<(&Download, &Progress)>,
    clock: impl Fn() -> NaiveDateTime,
) -> Result<bool> {
    let mut tx = db.begin().await.map_err(|_| DB)?;
    sqlx::raw_sql(
        "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ; SELECT pg_advisory_xact_lock(707);",
    )
    .execute(&mut *tx)
    .await
    .map_err(|_| DB)?;
    if universe(&mut tx, plan).await? != codes {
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
    let claim=sqlx::query("INSERT INTO jkc_publish.rounds(job,slot,expected_count) VALUES($1,$2,$3) ON CONFLICT DO NOTHING")
        .bind(plan.job.name()).bind(plan.slot).bind(codes.len() as i32).execute(&mut *tx).await.map_err(|_|DB)?;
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
        let complete: i64 = sqlx::query_scalar(
            "SELECT count(*) FROM fund_daily d WHERE trade_date=$1 AND code=ANY($2)
            AND close>0 AND nav>0 AND nav_date<=trade_date
            AND EXISTS(SELECT FROM ingest_point p WHERE p.code=d.code AND p.day=d.trade_date AND
            (p.kind='day' OR (p.kind='qt' AND p.observed::time>=time '15:00')))",
        )
        .bind(target)
        .bind(codes)
        .fetch_one(&mut *tx)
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
    if let Some((cfg, stats)) = download {
        check_download(cfg, clock(), points)?;
        finish_download(&mut tx, plan, stats, "ok").await?;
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
        let mut db = connect().await?;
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

async fn claim_download(db: &mut PgConnection, p: &Plan) -> Result<bool> {
    if sqlx::query_scalar::<_, bool>(
        "SELECT EXISTS(SELECT FROM jkc_publish.rounds WHERE job=$1 AND slot>=$2)",
    )
    .bind(p.job.name())
    .bind(p.slot)
    .fetch_one(&mut *db)
    .await
    .map_err(|_| DB)?
    {
        return Ok(false);
    }
    // A blocked provider or an uncertain previous interruption needs operator review.
    let n=sqlx::query("INSERT INTO ingest_download(job,slot,status,expected)
        SELECT $1,$2,'running',$3 WHERE NOT EXISTS(
            SELECT FROM ingest_download WHERE job=$1 AND (status IN ('running','blocked') OR slot>=$2))
        ON CONFLICT DO NOTHING")
        .bind(p.job.name()).bind(p.slot).bind(p.expected_count as i32)
        .execute(db).await.map_err(|_|DB)?.rows_affected();
    if n != 1 {
        return Err("download already attempted or supplier paused");
    }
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
    let mut db = tokio::time::timeout(Duration::from_secs(10), connect())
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

#[cfg(test)]
#[path = "peer_tests.rs"]
mod tests;
