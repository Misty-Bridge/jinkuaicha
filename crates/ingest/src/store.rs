use super::*;
use chrono::Duration;
use sqlx::{Error, PgPool};

pub async fn init(pool: &PgPool) -> Result<(), Error> {
    let mut tx = local_transaction(pool).await?;
    sqlx::query("SELECT pg_advisory_xact_lock(707)")
        .execute(&mut *tx)
        .await?;
    let empty: bool = sqlx::query_scalar("SELECT to_regclass('fund_daily') IS NULL")
        .fetch_one(&mut *tx)
        .await?;
    if empty {
        sqlx::raw_sql(include_str!("../../market/schema.sql"))
            .execute(&mut *tx)
            .await?;
    }
    // Upgrade only the guarded synthetic database. Use the same definitions as market.
    if sqlx::query_scalar::<_,bool>("SELECT to_regclass('fund_est_verified') IS NULL AND to_regclass('fund_est_evidence') IS NULL").fetch_one(&mut *tx).await? {
        let market=include_str!("../../market/schema.sql");
        let start=market.find("CREATE TABLE fund_est_evidence (").ok_or_else(||Error::Protocol("missing evidence schema".into()))?;
        let end=market[start..].find("CREATE VIEW fund_est_verified AS").ok_or_else(||Error::Protocol("missing verified view".into()))?+start;
        let stop=market[end..].find(';').ok_or_else(||Error::Protocol("invalid verified view".into()))?+end;
        sqlx::raw_sql(&market[start..=stop]).execute(&mut *tx).await?;
    }
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&mut *tx)
        .await?;
    sqlx::raw_sql("
        INSERT INTO fund_info(code,name,market,fund_type) VALUES ('599991','合成一号','SH','ETF') ON CONFLICT DO NOTHING;
        INSERT INTO fund_category VALUES ('599991','ETF') ON CONFLICT DO NOTHING;
        INSERT INTO trade_calendar(trade_date,is_trading) VALUES ('2026-06-12',true),('2026-06-13',false) ON CONFLICT DO NOTHING;")
        .execute(&mut *tx).await?;
    tx.commit().await
}
#[derive(Debug)]
pub struct Report {
    pub batch: Batch,
    pub staged: u64,
    pub daily: u64,
}
pub async fn run(pool: &PgPool, frame: Frame) -> Result<Report, Error> {
    persist(local_transaction(pool).await?, frame, None).await
}

pub(crate) async fn persist(
    mut tx: sqlx::Transaction<'_, sqlx::Postgres>,
    mut frame: Frame,
    task: Option<(Job, &[String])>,
) -> Result<Report, Error> {
    sqlx::query("SELECT pg_advisory_xact_lock(707)")
        .execute(&mut *tx)
        .await?;
    let scope = task.map(|(_, s)| s);
    let now = frame.beijing();
    let today = now.date();
    frame.trading_days = sqlx::query_scalar(
        "SELECT trade_date FROM trade_calendar WHERE is_trading AND trade_date BETWEEN $1 AND $2",
    )
    .bind(today - Duration::days(31))
    .bind(today)
    .fetch_all(&mut *tx)
    .await?
    .into_iter()
    .collect();
    frame.codes=sqlx::query_scalar("SELECT DISTINCT f.code FROM fund_info f JOIN fund_category c USING(code)
        WHERE c.category IN ('LOF','ETF') AND f.name NOT LIKE '%货币%' AND coalesce(f.fund_type,'') NOT LIKE '货币%' AND ($1::text[] IS NULL OR f.code=ANY($1))").bind(scope)
        .fetch_all(&mut *tx).await?.into_iter().collect();
    if let Some((job, requested)) = task {
        if requested.is_empty() || requested.iter().any(|c| !frame.codes.contains(c)) {
            return Err(Error::Protocol("ineligible scope".into()));
        }
        frame.codes = requested.iter().cloned().collect();
        let slot = crate::worker::slot(now);
        let inserted = sqlx::query(
            "INSERT INTO ingest_task(slot,scope,job) VALUES($1,$2,$3) ON CONFLICT DO NOTHING",
        )
        .bind(slot)
        .bind(requested)
        .bind(job.name())
        .execute(&mut *tx)
        .await?
        .rows_affected();
        if inserted == 0 {
            tx.rollback().await?;
            return Ok(Report {
                batch: Batch::default(),
                staged: 0,
                daily: 0,
            });
        }
    }
    let mut batch = frame.collect_for(task.map(|(job, _)| job));
    let mut daily = 0;
    let staged = sqlx::query(UPSERT_POINTS)
        .bind(sqlx::types::Json(&batch.points))
        .execute(&mut *tx)
        .await?
        .rows_affected();
    if let Some((job, _)) = task {
        if job != Job::Archive && batch.points.is_empty() {
            return Err(Error::Protocol("no output".into()));
        }
        if staged < batch.points.len() as u64 {
            let same:i64=sqlx::query_scalar("SELECT count(*) FROM jsonb_to_recordset($1)
                x(kind text,code text,day date,observed timestamp,data jsonb)
                JOIN ingest_point p USING(kind,code,day) WHERE p.observed=x.observed AND p.data=x.data")
                .bind(sqlx::types::Json(&batch.points)).fetch_one(&mut *tx).await?;
            if same as usize != batch.points.len() {
                return Err(Error::Protocol("stale inputs".into()));
            }
        }
    }
    let codes: Vec<_> = frame.codes.into_iter().collect();
    if batch.points.iter().any(|p| p.kind == "lsjz") && staged > 0 {
        let incoming: Vec<_> = batch
            .points
            .iter()
            .filter(|p| p.kind == "lsjz")
            .map(|p| p.code.clone())
            .collect();
        daily += sync_nav(&mut tx, &incoming, now).await?;
    }
    let yesterday = today - Duration::days(1);
    if task.is_none_or(|(job, _)| job == Job::Archive)
        && (now.hour(), now.minute()) == (8, 30)
        && frame.trading_days.contains(&yesterday)
    {
        daily += sqlx::query(include_str!("archive.sql"))
            .bind(yesterday)
            .bind(&codes)
            .execute(&mut *tx)
            .await?
            .rows_affected();
        let complete = archive_coverage(&mut tx, yesterday, &codes).await?;
        if complete as usize != codes.len() {
            batch.failed.push("daily_save")
        }
    }
    if scope.is_some() && (!batch.failed.is_empty() || batch.rejected != 0) {
        tx.rollback().await?;
        return Err(Error::Protocol("incomplete batch".into()));
    }
    let archive = task.is_some_and(|(job, _)| job == Job::Archive);
    if archive || daily > 0 || (staged > 0 && batch.points.iter().any(|p| p.kind == "lsjz")) {
        sqlx::query("REFRESH MATERIALIZED VIEW CONCURRENTLY fund_snapshot")
            .execute(&mut *tx)
            .await?;
    }
    if archive {
        verify_snapshot(&mut tx, yesterday, &codes).await?;
    }
    if let Some((job, scope)) = task {
        sqlx::query("UPDATE ingest_failure SET resolved_at=now() WHERE job=$1 AND scope=$2 AND slot=$3 AND resolved_at IS NULL")
          .bind(job.name()).bind(scope).bind(crate::worker::slot(now)).execute(&mut *tx).await?;
        sqlx::query("UPDATE ingest_health SET status='ok',checked_at=now() WHERE job=$1 AND scope=$2 AND slot=$3")
          .bind(job.name()).bind(scope).bind(crate::worker::slot(now)).execute(&mut *tx).await?;
    }
    tx.commit().await?;
    Ok(Report {
        batch,
        staged,
        daily,
    })
}

/// Fixed local endpoint, no DATABASE_URL or supplier client.
pub async fn connect() -> Result<PgPool, Error> {
    connect_with_limit(2).await
}
pub(crate) async fn single_connection() -> Result<PgPool, Error> {
    connect_with_limit(1).await
}
async fn connect_with_limit(limit: u32) -> Result<PgPool, Error> {
    use sqlx::postgres::{PgConnectOptions, PgPoolOptions, PgSslMode};
    let opts = PgConnectOptions::new_without_pgpass()
        .host("127.0.0.1")
        .port(55432)
        .username("postgres")
        .database("jkc_ingest")
        .ssl_mode(PgSslMode::Disable)
        .options([("statement_timeout", "60000"), ("lock_timeout", "3000")]);
    PgPoolOptions::new()
        .max_connections(limit)
        .acquire_timeout(std::time::Duration::from_secs(3))
        .connect_with(opts)
        .await
}
pub(crate) async fn local_transaction(
    pool: &PgPool,
) -> Result<sqlx::Transaction<'_, sqlx::Postgres>, Error> {
    let mut tx = pool.begin().await?;
    let isolated: bool=sqlx::query_scalar("SELECT current_database()='jkc_ingest' AND inet_server_addr()='127.0.0.1'::inet AND inet_server_port()=55432")
        .fetch_one(&mut *tx).await?;
    if !isolated {
        return Err(Error::Protocol("isolated replay database required".into()));
    }
    Ok(tx)
}

/// Values for the market module's Feed. Refresh outside request handlers.
/// Caller passes the current instant, never the vendor's observation timestamp.
#[derive(Debug, sqlx::FromRow)]
pub struct FreshQuote {
    pub code: String,
    pub price: f64,
    pub amount: Option<f64>,
    pub volume: i64,
    pub change_pct: Option<f64>,
    pub turnover_rate: Option<f64>,
    pub observed: NaiveDateTime,
}
pub async fn fresh_quotes(
    pool: &PgPool,
    at: DateTime<chrono::Utc>,
) -> Result<Vec<FreshQuote>, Error> {
    let now = at
        .with_timezone(&FixedOffset::east_opt(8 * 3600).unwrap())
        .naive_local();
    sqlx::query_as(
        "SELECT p.code,(data->>'price')::float8 price,
        CASE WHEN data->>'estimated' IS DISTINCT FROM 'true' THEN (data->>'amount')::float8 END amount,(data->>'volume')::bigint volume,
        (data->>'change_pct')::float8 change_pct,(data->>'turnover_rate')::float8 turnover_rate,
        p.observed FROM ingest_point p
        JOIN trade_calendar t ON t.trade_date=p.day AND t.is_trading
        WHERE p.kind='qt' AND p.day=$1::timestamp::date
        AND p.observed::date=p.day AND (p.data->>'price')::numeric>0 AND (p.data->>'price')::numeric<'Infinity'::numeric AND p.observed<=$1 AND p.observed>$1::timestamp-interval '360 seconds'",
    )
    .bind(now)
    .fetch_all(pool)
    .await
}

pub(crate) const UPSERT_POINTS:&str="INSERT INTO ingest_point AS p(kind,code,day,observed,data)
        SELECT * FROM jsonb_to_recordset($1) AS t(kind text,code text,day date,observed timestamp,data jsonb)
        ON CONFLICT(kind,code,day) DO UPDATE SET observed=excluded.observed,data=excluded.data
        WHERE p.observed<excluded.observed";

pub(crate) async fn sync_nav(
    tx: &mut sqlx::PgConnection,
    incoming: &[String],
    now: NaiveDateTime,
) -> Result<u64, Error> {
    let mut daily = 0;
    daily+=sqlx::query("INSERT INTO fund_daily AS d(code,trade_date,nav,nav_date,nav_source)
            SELECT code,day,(data->>'nav')::numeric,day,CASE WHEN data ? 'replay_ref' THEN 'public_nav' ELSE 'lsjz' END FROM ingest_point
            WHERE kind='lsjz' AND observed=$1 AND code=ANY($2)
            ON CONFLICT(code,trade_date) DO UPDATE SET nav=excluded.nav,nav_date=excluded.nav_date,
              nav_type='confirmed',nav_source=excluded.nav_source,premium_rate=CASE WHEN d.close>0 AND d.close<'Infinity'::numeric THEN round((d.close-excluded.nav)*100/excluded.nav,4) END,updated_at=now()
            WHERE (d.nav,d.nav_date) IS DISTINCT FROM (excluded.nav,excluded.nav_date) OR d.nav_type IS DISTINCT FROM 'confirmed'")
            .bind(now).bind(incoming).execute(&mut *tx).await?.rows_affected();
    daily += sqlx::query(
        "WITH latest AS (
            SELECT d.code,d.trade_date,d.close FROM fund_daily d
            JOIN (SELECT code,min(day) AS first_day FROM ingest_point
                WHERE kind='lsjz' AND observed=$2 AND code=ANY($1) GROUP BY code) changed USING(code)
            WHERE d.close>0 AND d.close<'Infinity'::numeric AND d.trade_date>=changed.first_day
        ), picked AS (
            SELECT l.*,n.day,(n.data->>'nav')::numeric AS nav, CASE WHEN n.data ? 'replay_ref' THEN 'public_nav' ELSE 'lsjz' END AS origin FROM latest l
            JOIN LATERAL (SELECT day,data FROM ingest_point WHERE code=l.code AND kind='lsjz'
                AND day<=l.trade_date ORDER BY day DESC LIMIT 1) n ON true
        ) UPDATE fund_daily d SET nav=p.nav,nav_date=p.day,nav_type='confirmed',nav_source=p.origin,
            premium_rate=round((p.close-p.nav)*100/p.nav,4),updated_at=now()
            FROM picked p WHERE d.code=p.code AND d.trade_date=p.trade_date
            AND (d.nav_date IS NULL OR d.nav_date<=p.day)
            AND ((d.nav,d.nav_date) IS DISTINCT FROM (p.nav,p.day) OR d.nav_type IS DISTINCT FROM 'confirmed')",
    )
    .bind(incoming)
    .bind(now)
    .execute(&mut *tx)
    .await?
    .rows_affected();
    sqlx::query("INSERT INTO fund_fee AS f(code,purchase_status,redeem_status,fetched_at)
            SELECT DISTINCT ON (code) code,data->>'purchase_status',data->>'redeem_status', coalesce((data->>'received_at')::timestamp, observed) AT TIME ZONE 'Asia/Shanghai'
            FROM ingest_point WHERE kind='lsjz' AND code=ANY($1) ORDER BY code,day DESC
            ON CONFLICT(code) DO UPDATE SET purchase_status=excluded.purchase_status,redeem_status=excluded.redeem_status,
            fetched_at=excluded.fetched_at WHERE f.fetched_at<excluded.fetched_at")
            .bind(incoming).execute(&mut *tx).await?;

    Ok(daily)
}

/// Count only complete daily rows backed by an actual closing point.
/// A conflicting sparse quote may not certify an unrelated existing close.
pub(crate) async fn archive_coverage(
    db: &mut sqlx::PgConnection,
    day: chrono::NaiveDate,
    codes: &[String],
) -> Result<i64, Error> {
    sqlx::query_scalar("SELECT count(*) FROM fund_daily d
        LEFT JOIN ingest_point b ON b.code=d.code AND b.day=d.trade_date AND b.kind='day'
        LEFT JOIN ingest_point q ON q.code=d.code AND q.day=d.trade_date AND q.kind='qt'
          AND q.observed::date=q.day AND q.observed::time>=time '15:00'
        WHERE d.trade_date=$1 AND d.code=ANY($2)
        AND d.close>0 AND d.close<'Infinity'::numeric AND d.nav>0 AND d.nav<'Infinity'::numeric
        AND d.nav_date<=d.trade_date AND d.nav_type='confirmed' AND d.close=coalesce(b.data->>'close',q.data->>'price')::numeric
        AND d.volume=(CASE WHEN b.code IS NULL THEN q.data ELSE b.data END->>'volume')::bigint
        AND d.volume>=0 AND d.premium_rate=round((d.close-d.nav)*100/nullif(d.nav,0),4)")
        .bind(day).bind(codes).fetch_one(db).await
}

pub(crate) async fn verify_snapshot(
    db: &mut sqlx::PgConnection,
    day: chrono::NaiveDate,
    codes: &[String],
) -> Result<(), Error> {
    let n: i64 = sqlx::query_scalar(
        "SELECT count(*) FROM fund_snapshot s
        JOIN fund_daily d ON d.code=s.code AND d.trade_date=s.trade_date
        WHERE s.code=ANY($1) AND s.trade_date>=$2 AND s.close=d.close AND s.nav=d.nav
        AND s.premium_rate=d.premium_rate AND s.amount IS NOT DISTINCT FROM d.amount
        AND s.volume IS NOT DISTINCT FROM d.volume",
    )
    .bind(codes)
    .bind(day)
    .fetch_one(db)
    .await?;
    if n as usize != codes.len() {
        return Err(Error::Protocol("snapshot verification failed".into()));
    }
    Ok(())
}
