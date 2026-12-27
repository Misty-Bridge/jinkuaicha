//! Scheduled ingestion with explicit source selection.
//! No schema creation or synthetic seed data here.
use crate::{store, valid, Frame, Job};
use chrono::{FixedOffset, NaiveDateTime, Timelike, Utc};
use sqlx::{
    postgres::{PgConnectOptions, PgPoolOptions, PgSslMode},
    PgPool,
};
use std::{io::Read, path::PathBuf, time::Duration};
use tokio::time::{sleep, timeout};

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct Config {
    enabled: bool,
    #[serde(default)]
    inbox: PathBuf,
    #[serde(default)]
    http_jobs: Vec<Job>,
    codes: Vec<String>,
    timeout_secs: u64,
    retries: u8,
}
impl Config {
    fn checked(mut self) -> Result<Self, ()> {
        if !self.enabled
            || (if self.http_jobs.is_empty() {
                !self.inbox.is_absolute()
            } else {
                !self.inbox.as_os_str().is_empty()
                    || self.http_jobs.contains(&Job::Archive)
                    || self
                        .http_jobs
                        .iter()
                        .enumerate()
                        .any(|(i, j)| self.http_jobs[..i].contains(j))
            })
            || self.codes.is_empty()
            || self.codes.len() > 50
            || !self.codes.iter().all(|s| valid(s))
            || !(1..=60).contains(&self.timeout_secs)
            || self.retries > 2
        {
            return Err(());
        }
        self.codes.sort();
        if self.codes.windows(2).any(|w| w[0] == w[1]) {
            return Err(());
        }
        Ok(self)
    }
}
pub(crate) fn read_json<T: serde::de::DeserializeOwned>(path: PathBuf, max: u64) -> Result<T, ()> {
    let metadata = std::fs::symlink_metadata(&path).map_err(|_| ())?;
    if !metadata.is_file() || metadata.len() > max {
        return Err(());
    }
    let mut data = Vec::new();
    std::fs::File::open(path)
        .map_err(|_| ())?
        .take(max + 1)
        .read_to_end(&mut data)
        .map_err(|_| ())?;
    if data.len() as u64 > max {
        return Err(());
    }
    serde_json::from_slice(&data).map_err(|_| ())
}
pub(crate) fn now() -> NaiveDateTime {
    Utc::now()
        .with_timezone(&FixedOffset::east_opt(8 * 3600).unwrap())
        .naive_local()
}
fn minute(t: NaiveDateTime) -> NaiveDateTime {
    t.with_second(0).unwrap().with_nanosecond(0).unwrap()
}
pub(crate) fn slot(t: NaiveDateTime) -> NaiveDateTime {
    minute(t).with_minute(t.minute() / 5 * 5).unwrap()
}
// Catch up only after activation and within the original archive day.
// Keep the original slot so retries resolve exactly one durable receipt.
pub(crate) async fn archive_due(
    pool: &PgPool,
    codes: &[String],
    due: NaiveDateTime,
    close: NaiveDateTime,
) -> Result<bool, ()> {
    sqlx::query(
        "INSERT INTO ingest_archive_start(scope,first_slot) VALUES($1,$2) ON CONFLICT DO NOTHING",
    )
    .bind(codes)
    .bind(due)
    .execute(pool)
    .await
    .map_err(|_| ())?;
    if due < close {
        return Ok(false);
    }
    sqlx::query_scalar(
        "SELECT EXISTS(SELECT FROM ingest_archive_start WHERE scope=$1 AND first_slot<=$2)
        AND NOT EXISTS(SELECT FROM ingest_task WHERE scope=$1 AND slot=$2 AND job='daily_save')",
    )
    .bind(codes)
    .bind(close)
    .fetch_one(pool)
    .await
    .map_err(|_| ())
}

async fn attempt(
    pool: &PgPool,
    config: &Config,
    due: NaiveDateTime,
    clock: NaiveDateTime,
    vendor: Option<&crate::vendor::Vendor>,
) -> Result<(), ()> {
    if slot(clock) != due {
        return Err(());
    }
    let day = due.date();
    let yesterday = day.pred_opt().ok_or(())?;
    let close_slot = day.and_hms_opt(8, 30, 0).ok_or(())?;
    let can_archive = vendor.is_none()
        || config
            .http_jobs
            .iter()
            .any(|j| matches!(j, Job::Quote | Job::Bar));
    let archive = can_archive && archive_due(pool, &config.codes, due, close_slot).await?;
    let (today_open, prev_open): (Option<bool>, Option<bool>) = sqlx::query_as(
        "SELECT (SELECT is_trading FROM trade_calendar WHERE trade_date=$1),
                (SELECT is_trading FROM trade_calendar WHERE trade_date=$2)",
    )
    .bind(day)
    .bind(yesterday)
    .fetch_one(pool)
    .await
    .map_err(|_| ())?;
    if today_open.is_none() || (archive && prev_open.is_none()) {
        if archive {
            crate::remote::health(
                pool,
                "daily_save",
                &config.codes,
                close_slot,
                "calendar_missing",
            )
            .await
            .map_err(|_| ())?;
        }
        crate::remote::slot_health(pool, &config.codes, due, "calendar_missing").await;
        return Err(());
    }
    let trading = today_open.ok_or(())?;
    let closing = archive && prev_open.ok_or(())?;
    let nav = due.minute() == 0 && due.hour().is_multiple_of(2);
    let mut success = true;
    if closing {
        let frame = Frame {
            at: close_slot
                .and_local_timezone(FixedOffset::east_opt(28800).unwrap())
                .single()
                .ok_or(())?,
            trading_days: Default::default(),
            codes: Default::default(),
            quotes: vec![],
            nav: Default::default(),
            bars: serde_json::Value::Null,
        };
        success = execute(pool, config, frame, Job::Archive, yesterday, true)
            .await
            .is_ok();
    }
    if let Some(client) = vendor {
        if crate::remote::tasks(
            pool,
            client,
            &config.codes,
            &config.http_jobs,
            due,
            clock,
            trading,
        )
        .await
        .is_err()
        {
            success = false
        }
    } else if trading || nav {
        let path = config
            .inbox
            .join(format!("{}.json", due.format("%Y%m%d%H%M")));
        let input = tokio::task::spawn_blocking(move || read_json::<Frame>(path, 4 * 1024 * 1024))
            .await
            .map_err(|_| ())?
            .ok()
            .filter(|f| minute(f.beijing()) == due && f.beijing() <= clock);
        let Some(frame) = input else {
            for j in [Job::Quote, Job::Nav, Job::Bar] {
                if crate::remote::scheduled(j, due, trading) {
                    crate::remote::health(pool, j.name(), &config.codes, due, "input_unavailable")
                        .await
                        .map_err(|_| ())?;
                }
            }
            crate::remote::slot_health(pool, &config.codes, due, "input_unavailable").await;
            return Err(());
        };
        for (active, job) in [
            (trading, Job::Quote),
            (nav, Job::Nav),
            (trading && (due.hour(), due.minute()) == (20, 30), Job::Bar),
        ] {
            if active
                && execute(pool, config, frame.clone(), job, day, trading)
                    .await
                    .is_err()
            {
                success = false;
            }
        }
    }
    crate::remote::slot_health(
        pool,
        &config.codes,
        due,
        if success { "ok" } else { "failed" },
    )
    .await;
    success.then_some(()).ok_or(())
}
async fn execute(
    pool: &PgPool,
    config: &Config,
    frame: Frame,
    job: Job,
    day: chrono::NaiveDate,
    expected: bool,
) -> Result<(), ()> {
    let due = slot(frame.beijing());
    crate::remote::health(pool, job.name(), &config.codes, due, "running")
        .await
        .map_err(|_| ())?;
    let result = execute_inner(pool, config, frame, job, day, expected).await;
    let label = if result.is_ok() { "ok" } else { "failed" };
    crate::remote::health(pool, job.name(), &config.codes, due, label)
        .await
        .map_err(|_| ())?;
    result
}
async fn execute_inner(
    pool: &PgPool,
    config: &Config,
    frame: Frame,
    job: Job,
    day: chrono::NaiveDate,
    expected: bool,
) -> Result<(), ()> {
    let mut tx = pool.begin().await.map_err(|_| ())?;
    let value: bool =
        sqlx::query_scalar("SELECT is_trading FROM trade_calendar WHERE trade_date=$1 FOR SHARE")
            .bind(day)
            .fetch_one(&mut *tx)
            .await
            .map_err(|_| ())?;
    if value != expected {
        return Err(());
    }
    store::persist(tx, frame, Some((job, &config.codes)))
        .await
        .map_err(|_| ())?;
    Ok(())
}

async fn schedule(pool: &PgPool, config: &Config, vendor: Option<&crate::vendor::Vendor>) {
    let stop = shutdown();
    tokio::pin!(stop);
    let mut previous = None;
    loop {
        let due = slot(now());
        if previous != Some(due) {
            previous = Some(due);
            let mut ok = false;
            for n in 0..=config.retries {
                if n > 0 {
                    tokio::select! {_=&mut stop=>return,_=sleep(Duration::from_secs(5*u64::from(n)))=>()};
                }
                if slot(now()) != due {
                    break;
                }
                let outcome = tokio::select! {
                    biased;
                    _=&mut stop=>{
                        let _=timeout(Duration::from_secs(3),crate::remote::slot_health(pool,&config.codes,due,"cancelled")).await;
                        return
                    },
                    outcome=timeout(Duration::from_secs(config.timeout_secs),attempt(pool, config, due, now(), vendor))=>outcome
                };
                match outcome {
                    Ok(Ok(())) => {
                        ok = true;
                        break;
                    }
                    Err(_) => {
                        crate::remote::slot_health(pool, &config.codes, due, "timeout").await;
                    }
                    _ => {}
                }
            }
            if !ok {
                eprintln!("slot {due} failed; no further attempts this interval")
            }
        }
        tokio::select! {_=&mut stop=>return,_=sleep(Duration::from_secs(2))=>()};
    }
}

/// Requires --serve, explicit process opt-in, and an enabled configuration.
/// Never print the connection settings, provider response or SQL error.
pub async fn serve(path: PathBuf) -> Result<(), &'static str> {
    if std::env::var("JKC_INGEST_ENABLED").as_deref() != Ok("1") {
        return Err("worker disabled");
    }
    let cfg = read_json::<Config>(path, 16384)
        .and_then(Config::checked)
        .map_err(|_| "invalid or disabled configuration")?;
    let vendor = if cfg.http_jobs.is_empty() {
        None
    } else {
        if std::env::var("JKC_INGEST_HTTP").as_deref() != Ok("1") {
            return Err("external access disabled");
        }
        Some(crate::vendor::Vendor::new(cfg.timeout_secs).map_err(|_| "client unavailable")?)
    };
    let url =
        std::env::var("JKC_INGEST_DATABASE_URL").map_err(|_| "worker database not configured")?;
    let options = url
        .parse::<PgConnectOptions>()
        .map_err(|_| "invalid worker database")?
        .ssl_mode(PgSslMode::VerifyFull)
        .options([("statement_timeout", "60000"), ("lock_timeout", "3000")]);
    let pool = PgPoolOptions::new()
        .max_connections(2)
        .acquire_timeout(Duration::from_secs(3))
        .connect_with(options)
        .await
        .map_err(|_| "worker database unavailable")?;
    schedule(&pool, &cfg, vendor.as_ref()).await;
    let _ = timeout(Duration::from_secs(3), pool.close()).await;
    Ok(())
}
pub(crate) async fn shutdown() {
    #[cfg(unix)]
    {
        use tokio::signal::unix::{signal, SignalKind};
        let Ok(mut term) = signal(SignalKind::terminate()) else {
            return;
        };
        tokio::select! {_=term.recv()=>(),_=tokio::signal::ctrl_c()=>()}
    }
    #[cfg(not(unix))]
    let _ = tokio::signal::ctrl_c().await;
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn config_and_slot_limits() {
        let cfg = || Config {
            enabled: true,
            http_jobs: vec![],
            inbox: std::env::temp_dir(),
            codes: vec!["599991".into()],
            timeout_secs: 12,
            retries: 1,
        };
        assert!(cfg().checked().is_ok());
        assert!(Config {
            enabled: false,
            ..cfg()
        }
        .checked()
        .is_err());
        assert!(Config {
            codes: vec![],
            ..cfg()
        }
        .checked()
        .is_err());
        assert!(Config {
            retries: 3,
            ..cfg()
        }
        .checked()
        .is_err());
        assert!(Config {
            timeout_secs: 61,
            ..cfg()
        }
        .checked()
        .is_err());
        let t = "2026-06-12T20:34:59".parse().unwrap();
        assert_eq!(slot(t).to_string(), "2026-06-12 20:30:00");
    }
}
#[cfg(test)]
#[tokio::test]
#[ignore = "requires isolated local PostgreSQL"]
async fn controlled_inbox() {
    let pool = store::connect().await.unwrap();
    store::init(&pool).await.unwrap();
    let cfg = Config {
        enabled: true,
        http_jobs: vec![],
        inbox: PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("tests/inbox"),
        codes: vec!["599991".into()],
        timeout_secs: 10,
        retries: 0,
    }
    .checked()
    .unwrap();
    let good = "2026-06-12T20:30:00".parse().unwrap();
    let bad = "2026-06-12T22:00:00".parse().unwrap();
    for _ in 0..2 {
        attempt(&pool, &cfg, good, good, None).await.unwrap();
    }
    assert!(attempt(&pool, &cfg, bad, bad, None).await.is_err());
    let missing = "2026-06-14T20:30:00".parse().unwrap();
    assert!(attempt(&pool, &cfg, missing, missing, None).await.is_err());
    let closed = "2026-06-13T20:30:00".parse().unwrap();
    attempt(&pool, &cfg, closed, closed, None).await.unwrap();
    let slots: Vec<NaiveDateTime> = sqlx::query_scalar(
        "SELECT slot FROM ingest_task WHERE ((slot=$1 AND job='day') OR (slot=$2 AND job='lsjz')) AND scope=ARRAY['599991']",
    )
    .bind(good)
    .bind(bad)
    .fetch_all(&pool)
    .await
    .unwrap();
    assert_eq!(slots, [good]);
    pool.close().await;
}
