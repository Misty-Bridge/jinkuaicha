use crate::{
    estimate, profiles, store,
    vendor::{self, Fault, Result, Vendor},
    worker, Job,
};
use chrono::{Datelike, NaiveDateTime, Timelike, Weekday};
use serde_json::Value;
use sqlx::PgPool;
use std::time::Duration;

pub(crate) fn scheduled(job: Job, due: NaiveDateTime, open: bool) -> bool {
    let time = due.hour() * 100 + due.minute();
    match job {
        Job::Quote => open,
        Job::Nav => due.minute() == 0 && due.hour().is_multiple_of(2),
        Job::Bar => open && time == 2030,
        Job::Info | Job::Fee => {
            time == 900 && !matches!(due.weekday(), Weekday::Sat | Weekday::Sun)
        }
        Job::Holdings => time == 800 && due.weekday() == Weekday::Sat,
        Job::Estimate => {
            open && (925..2300).contains(&time)
                && (time <= 1510 || time == 1515 || due.minute() == 0)
        }
        Job::Archive => false,
    }
}

pub(crate) async fn slot_health(pool: &PgPool, codes: &[String], due: NaiveDateTime, status: &str) {
    if matches!(status, "timeout" | "cancelled") {
        // Dropping a pending COMMIT future has an ambiguous outcome. A committed receipt wins.
        let interrupted=sqlx::query("WITH interrupted AS (
          UPDATE ingest_health h SET checked_at=now(),status=CASE WHEN EXISTS(
             SELECT FROM ingest_task t WHERE t.job=h.job AND t.slot=h.slot AND t.scope=h.scope)
             THEN 'ok' ELSE $3 END
          WHERE h.scope=$1 AND h.slot=$2 AND h.status='running' RETURNING job,scope,slot,status
        ) INSERT INTO ingest_failure AS f(job,scope,slot,status)
        SELECT job,scope,slot,status FROM interrupted WHERE status=$3
        ON CONFLICT(job,scope,slot) DO UPDATE SET attempts=f.attempts+1,status=excluded.status,updated_at=now()
        WHERE f.resolved_at IS NULL")
            .bind(codes).bind(due).bind(status).execute(pool).await;
        if interrupted.is_err() {
            eprintln!("interruption status unavailable")
        }
    }
    if health(pool, "slot", codes, due, status).await.is_err() {
        eprintln!("worker health unavailable")
    }
}

pub(crate) async fn health(
    pool: &PgPool,
    job: &str,
    codes: &[String],
    due: NaiveDateTime,
    status: &str,
) -> Result<()> {
    if job != "slot" && !matches!(status, "running" | "ok") {
        sqlx::query("INSERT INTO ingest_failure AS f(job,scope,slot,status)
            SELECT $1,$2,$3,$4 WHERE NOT EXISTS(SELECT FROM ingest_task WHERE job=$1 AND scope=$2 AND slot=$3)
            ON CONFLICT(job,scope,slot) DO UPDATE SET status=excluded.status,attempts=f.attempts+1,updated_at=now()
            WHERE f.resolved_at IS NULL").bind(job).bind(codes).bind(due).bind(status).execute(pool).await?;
    }
    sqlx::query("INSERT INTO ingest_health AS h(job,scope,slot,status) VALUES($1,$2,$3,$4)
        ON CONFLICT(job,scope) DO UPDATE SET slot=excluded.slot,status=excluded.status,checked_at=now()
        WHERE h.slot<excluded.slot OR (h.slot=excluded.slot AND h.status<>'ok')")
        .bind(job).bind(codes).bind(due).bind(status).execute(pool).await?;
    Ok(())
}

pub(crate) async fn tasks(
    pool: &PgPool,
    client: &Vendor,
    codes: &[String],
    jobs: &[Job],
    due: NaiveDateTime,
    clock: NaiveDateTime,
    open: bool,
) -> Result<()> {
    let mut fault = None;
    for job in [
        Job::Quote,
        Job::Nav,
        Job::Bar,
        Job::Estimate,
        Job::Info,
        Job::Fee,
        Job::Holdings,
    ] {
        if !jobs.contains(&job) || !scheduled(job, due, open) {
            continue;
        }
        let done: bool = sqlx::query_scalar(
            "SELECT EXISTS(SELECT FROM ingest_task WHERE job=$1 AND scope=$2 AND slot=$3)",
        )
        .bind(job.name())
        .bind(codes)
        .bind(due)
        .fetch_one(pool)
        .await?;
        if done {
            health(pool, job.name(), codes, due, "ok").await?;
            continue;
        }
        health(pool, job.name(), codes, due, "running").await?;
        let result = one(pool, client, codes, job, due, clock, open).await;
        let label = match result {
            Ok(()) => "ok",
            Err(e) => {
                fault = Some(e);
                e.tag()
            }
        };
        health(pool, job.name(), codes, due, label).await?;
    }
    fault.map_or(Ok(()), Err)
}

async fn one(
    pool: &PgPool,
    client: &Vendor,
    codes: &[String],
    job: Job,
    due: NaiveDateTime,
    clock: NaiveDateTime,
    open: bool,
) -> Result<()> {
    let count: i64 = sqlx::query_scalar(
        "SELECT count(*) FROM fund_info f WHERE f.code=ANY($1)
        AND f.name NOT LIKE '%货币%' AND coalesce(f.fund_type,'') NOT LIKE '货币%'
        AND EXISTS(SELECT FROM fund_category c WHERE c.code=f.code AND c.category IN ('ETF','LOF'))
        AND EXISTS(SELECT FROM trade_calendar WHERE trade_date=$2 AND is_trading=$3)",
    )
    .bind(codes)
    .bind(due.date())
    .bind(open)
    .fetch_one(pool)
    .await?;
    if count as usize != codes.len() || codes.is_empty() || codes.len() > 50 {
        return Err(Fault::Invalid);
    }
    #[cfg(not(test))]
    if worker::slot(worker::now()) != due {
        return Err(Fault::Stale);
    }
    let mut frame = None;
    let rows = match job {
        Job::Quote | Job::Bar | Job::Nav => {
            let mut f = client.fetch(job, codes, clock).await?;
            #[cfg(not(test))]
            {
                f.at = chrono::Utc::now().fixed_offset();
            }
            #[cfg(test)]
            {
                f.at = clock
                    .and_local_timezone(chrono::FixedOffset::east_opt(28800).unwrap())
                    .unwrap();
            }
            if worker::slot(f.beijing()) != due {
                return Err(Fault::Stale);
            }
            vendor::validate_fresh(&f, job, codes)?;
            if job == Job::Nav {
                for c in codes {
                    let date = f.nav[c]["Data"]["LSJZList"][0]["FSRQ"]
                        .as_str()
                        .ok_or(Fault::Invalid)?;
                    let older:bool=sqlx::query_scalar("SELECT EXISTS(SELECT FROM fund_daily WHERE code=$1 AND nav_date>$2::text::date)")
                        .bind(c).bind(date).fetch_one(pool).await?;
                    if older {
                        return Err(Fault::Stale);
                    }
                }
            }
            frame = Some(f);
            Value::Null
        }
        Job::Info | Job::Fee | Job::Holdings => {
            let mut rows = vec![];
            for (i, c) in codes.iter().enumerate() {
                if i > 0 {
                    tokio::time::sleep(Duration::from_millis(250)).await
                }
                let raw = client.f10(c, job.name()).await?;
                let mut item = profiles::parse(job, &raw, due.date())?;
                item["code"] = Value::String(c.clone());
                rows.push(item)
            }
            Value::Array(rows)
        }
        Job::Estimate => estimate::collect(pool, client, codes, clock).await?,
        Job::Archive => return Err(Fault::Invalid),
    };
    let mut tx = pool.begin().await?;
    let confirmed: bool =
        sqlx::query_scalar("SELECT is_trading FROM trade_calendar WHERE trade_date=$1 FOR SHARE")
            .bind(due.date())
            .fetch_one(&mut *tx)
            .await?;
    if confirmed != open {
        return Err(Fault::Invalid);
    }
    if let Some(f) = frame {
        store::persist(tx, f, Some((job, codes))).await?;
        return Ok(());
    }
    sqlx::query("SELECT pg_advisory_xact_lock(707)")
        .execute(&mut *tx)
        .await?;
    let inserted = sqlx::query(
        "INSERT INTO ingest_task(job,scope,slot) VALUES($1,$2,$3) ON CONFLICT DO NOTHING",
    )
    .bind(job.name())
    .bind(codes)
    .bind(due)
    .execute(&mut *tx)
    .await?;
    if inserted.rows_affected() == 0 {
        tx.rollback().await?;
        return Ok(());
    }
    let sql=match job {
        Job::Info=>"UPDATE fund_info f SET name=r.name,fund_type=r.fund_type,index_code=coalesce(r.index_code,f.index_code),
            aum=coalesce(r.aum,f.aum),listing_date=coalesce(r.listing_date,f.listing_date),updated_at=now()
            FROM jsonb_to_recordset($1) r(code text,name text,fund_type text,index_code text,aum numeric,listing_date date)
            WHERE f.code=r.code",
        Job::Fee=>"INSERT INTO fund_fee AS f(code,purchase_fee_rate,redemption_fee_rate,purchase_limit)
            SELECT code,purchase_fee_rate,redemption_fee_rate,purchase_limit
            FROM jsonb_to_recordset($1) r(code text,purchase_fee_rate numeric,redemption_fee_rate numeric,purchase_limit numeric)
            ON CONFLICT(code) DO UPDATE SET purchase_fee_rate=coalesce(excluded.purchase_fee_rate,f.purchase_fee_rate),
            redemption_fee_rate=coalesce(excluded.redemption_fee_rate,f.redemption_fee_rate),
            purchase_limit=CASE WHEN EXISTS(SELECT FROM jsonb_array_elements($1) x WHERE x->>'code'=f.code AND x->>'has_limit'='true')
             THEN excluded.purchase_limit ELSE f.purchase_limit END",
        Job::Holdings=>"WITH dated AS (INSERT INTO fund_holdings AS h(code,quarter,report_date,holdings)
            SELECT code,quarter,report_date,holdings FROM jsonb_to_recordset($1) r(code text,quarter text,report_date date,holdings jsonb)
            ON CONFLICT(code) DO UPDATE SET quarter=excluded.quarter,report_date=excluded.report_date,
            holdings=excluded.holdings,updated_at=now() WHERE h.report_date IS NULL OR h.report_date<excluded.report_date
                OR (h.report_date=excluded.report_date AND h.holdings=excluded.holdings AND h.quarter=excluded.quarter)
            RETURNING code,quarter,report_date,holdings)
            INSERT INTO ingest_holding_evidence AS e(code,source,quarter,report_date,holdings)
            SELECT code,'f10_dated',quarter,report_date,holdings FROM dated
            ON CONFLICT(code) DO UPDATE SET source=excluded.source,quarter=excluded.quarter,
              report_date=excluded.report_date,holdings=excluded.holdings,revision=e.revision+1,verified_at=clock_timestamp()",
        Job::Estimate=>"WITH basis AS MATERIALIZED (
            SELECT r.*, e.source,e.quarter,e.report_date,e.holdings FROM jsonb_to_recordset($1)
            r(code text,est_nav numeric,est_change_pct numeric,holdings_contrib numeric,index_contrib numeric,coverage numeric,nav numeric,revision bigint,inputs jsonb)
            JOIN fund_snapshot s ON s.code=r.code AND s.nav=r.nav
            JOIN ingest_holding_evidence e ON e.code=r.code AND e.revision=r.revision
            JOIN fund_holdings h ON h.code=e.code AND h.report_date=e.report_date AND h.holdings=e.holdings AND h.quarter=e.quarter
            FOR SHARE OF h,e
        ), inserted AS (
            INSERT INTO fund_est_nav(code,trade_date,snapshot_time,est_nav,est_change_pct,holdings_contrib,index_contrib,coverage,nav)
            SELECT code,$2::timestamp::date,$2::timestamp AT TIME ZONE 'Asia/Shanghai',est_nav,est_change_pct,
              holdings_contrib,index_contrib,coverage,nav FROM basis
            ON CONFLICT DO NOTHING RETURNING *
        ) INSERT INTO fund_est_evidence(code,trade_date,snapshot_time,source,quarter,report_date,holdings,revision,inputs,slice)
          SELECT i.code,i.trade_date,i.snapshot_time,b.source,b.quarter,b.report_date,b.holdings,b.revision,b.inputs,to_jsonb(i)
          FROM inserted i JOIN basis b ON b.code=i.code",
        _=>return Err(Fault::Invalid)
    };
    let mut q = sqlx::query(sql).bind(rows);
    if job == Job::Estimate {
        q = q.bind(clock)
    }
    if q.execute(&mut *tx).await?.rows_affected() as usize != codes.len() {
        return Err(Fault::Stale);
    }
    if job == Job::Info {
        sqlx::query("REFRESH MATERIALIZED VIEW CONCURRENTLY fund_snapshot")
            .execute(&mut *tx)
            .await?;
    }
    sqlx::query("UPDATE ingest_failure SET resolved_at=now() WHERE job=$1 AND scope=$2 AND slot=$3 AND resolved_at IS NULL")
        .bind(job.name()).bind(codes).bind(due).execute(&mut *tx).await?;
    sqlx::query("UPDATE ingest_health SET status='ok',checked_at=now() WHERE job=$1 AND scope=$2 AND slot=$3")
        .bind(job.name()).bind(codes).bind(due).execute(&mut *tx).await?;
    tx.commit().await?;
    Ok(())
}

#[cfg(test)]
mod boundaries {
    use super::*;
    #[test]
    fn calendar_and_after_hours() {
        let active = |time: &str| {
            scheduled(
                Job::Estimate,
                format!("2026-06-12T{time}:00").parse().unwrap(),
                true,
            )
        };
        for t in ["09:25", "15:10", "15:15", "16:00", "22:00"] {
            assert!(active(t));
        }
        for t in ["09:20", "15:20", "22:55", "23:00"] {
            assert!(!active(t));
        }
        let sat = "2026-06-13T08:00:00".parse().unwrap();
        assert!(scheduled(Job::Nav, sat, false));
        assert!(scheduled(Job::Holdings, sat, false));
        assert!(!scheduled(Job::Quote, sat, false));
        assert!(!scheduled(Job::Estimate, sat, false));
    }
}
