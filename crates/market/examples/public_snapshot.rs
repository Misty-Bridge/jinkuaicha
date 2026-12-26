//! Explicit, local-only closing snapshot. No server routes or upload code.
use chrono::{DateTime, Duration, NaiveDate, Utc};
use jkc_market::math::{average_3d, premium};
use serde::{Deserialize, Serialize};
use serde_json::Value;
use sqlx::{Connection, PgConnection};
use std::{
    fs::OpenOptions,
    io::{Read, Write},
    time::Instant,
};

const FORMAT: &str = "jkc-closing-v1";
const MAX_ROWS: usize = 10_000;
const MAX_BYTES: usize = 8 * 1024 * 1024;
const LOCAL: &str = "postgresql://postgres@127.0.0.1:55432/jkc_market?sslmode=disable";
type Result<T> = std::result::Result<T, &'static str>;

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Artifact {
    version: String,
    generated_at: DateTime<Utc>,
    expected_close: NaiveDate,
    expires_at: DateTime<Utc>,
    source: Source,
    lof: Vec<Row>,
    etf: Vec<Row>,
}
#[derive(Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "snake_case")]
enum Source {
    Synthetic,
    LocalClosing,
}
#[derive(Serialize, Deserialize, Clone, Copy, PartialEq, Eq, Debug)]
#[serde(rename_all = "snake_case")]
enum State {
    Current,
    Missing,
    Stale,
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Row {
    code: String,
    name: String,
    market: String,
    fund_type: Option<String>,
    trade_date: Option<NaiveDate>,
    nav_date: Option<NaiveDate>,
    price: Option<f64>,
    nav: Option<f64>,
    premium_rate: Option<f64>,
    avg_premium_3d: Option<f64>,
    amount: Option<f64>,
    volume: Option<i64>,
    change_pct: Option<f64>,
    turnover_rate: Option<f64>,
    is_suspended: Option<bool>,
    can_purchase: Option<bool>,
    state: State,
}
impl Row {
    fn state(&self, expected: NaiveDate) -> State {
        if self.trade_date.is_none()
            || self.nav_date.is_none()
            || self.price.is_none()
            || self.nav.is_none()
        {
            State::Missing
        } else if self.trade_date != Some(expected)
            || self
                .nav_date
                .is_some_and(|d| d < expected - Duration::days(14))
        {
            State::Stale
        } else {
            State::Current
        }
    }
}
fn sh_day(t: DateTime<Utc>) -> NaiveDate {
    (t + Duration::hours(8)).date_naive()
}
fn close(day: NaiveDate) -> DateTime<Utc> {
    day.and_hms_opt(7, 0, 0).unwrap().and_utc()
}
fn expiry(day: NaiveDate) -> DateTime<Utc> {
    close(day) + Duration::hours(96)
}

impl Artifact {
    fn valid_at(&self, now: DateTime<Utc>) -> bool {
        now < self.expires_at
    }
    fn validate(&self, now: DateTime<Utc>) -> Result<()> {
        if self.version != FORMAT
            || self.generated_at > now
            || self.expected_close > sh_day(self.generated_at)
            || self.expected_close < NaiveDate::from_ymd_opt(1990, 1, 1).unwrap()
            || close(self.expected_close) > self.generated_at
            || self.expires_at != expiry(self.expected_close)
        {
            return Err("invalid version or timestamp");
        }
        for rows in [&self.lof, &self.etf] {
            if rows.is_empty()
                || rows.len() > MAX_ROWS
                || rows.windows(2).any(|w| w[0].code >= w[1].code)
            {
                return Err("empty, duplicate, unsorted or oversized board");
            }
            for r in rows {
                if r.code.len() != 6
                    || !r.code.bytes().all(|x| x.is_ascii_digit())
                    || r.name.trim().is_empty()
                    || r.name.chars().count() > 100
                    || r.name.chars().any(char::is_control)
                    || r.market.len() > 12
                    || r.fund_type.as_ref().is_some_and(|x| x.len() > 100)
                    || r.trade_date.is_some_and(|d| d > self.expected_close)
                    || r.nav_date.is_some_and(|d| Some(d) > r.trade_date)
                    || r.price.is_some_and(|n| n <= 0.)
                    || r.nav.is_some_and(|n| n <= 0.)
                    || r.volume.is_some_and(|v| v < 0)
                    || r.amount.is_some_and(|v| v < 0.)
                    || r.state != r.state(self.expected_close)
                    || r.premium_rate != premium(r.price, r.nav)
                {
                    return Err("invalid public fields or inconsistent classification");
                }
            }
        }
        Ok(())
    }
    fn report(&self, bytes: usize, now: DateTime<Utc>) -> Result<()> {
        self.validate(now)?;
        let expired = !self.valid_at(now);
        let mut usable = true;
        println!("version={} synthetic={} expected_close={} generated_at={} expires_at={} expired={} bytes={bytes}",
            self.version,self.source==Source::Synthetic,self.expected_close,self.generated_at,self.expires_at,expired);
        for (board, rows) in [("LOF", &self.lof), ("ETF", &self.etf)] {
            let current = rows.iter().filter(|r| r.state == State::Current).count();
            let missing = rows.iter().filter(|r| r.state == State::Missing).count();
            let stale = rows.len() - current - missing;
            usable &= current > 0;
            println!("{board} rows={} current_at_export={current} missing={missing} stale={stale} latest_close={:?}",rows.len(),rows.iter().filter_map(|r|r.trade_date).max());
        }
        if expired || !usable {
            return Err("expired or no current rows in a board");
        }
        Ok(())
    }
}

// Explicit projection only. Never serialize an unfiltered database record.
const PUBLIC_SQL: &str = r#"
 SELECT m.category,jsonb_build_object(
  'code',s.code,'name',s.name,'market',s.market,'fund_type',s.fund_type,
  'trade_date',s.trade_date,'nav_date',d.nav_date,'price',CASE WHEN s.close>0 AND s.close<'Infinity'::numeric THEN s.close END,
  'nav',CASE WHEN s.nav>0 AND s.nav<'Infinity'::numeric THEN s.nav END,'amount',s.amount,'volume',s.volume,
  'change_pct',s.change_pct,'turnover_rate',s.turnover_rate,
  'is_suspended',coalesce((to_jsonb(s)->>'is_suspended')::boolean,to_jsonb(s)->>'suspension_status'='suspended'),
  'can_purchase',CASE to_jsonb(s)->>'purchase_status' WHEN 'open' THEN true WHEN 'restricted' THEN true WHEN 'suspended' THEN false END,
  'state','missing'),r.rates
 FROM (SELECT DISTINCT code,category FROM fund_category WHERE category IN ('ETF','LOF')) m
 JOIN fund_snapshot s ON s.code=m.code
 LEFT JOIN LATERAL (SELECT nav_date FROM fund_daily
   WHERE code=s.code AND trade_date=s.trade_date AND nav=s.nav LIMIT 1) d ON true
 LEFT JOIN LATERAL (
   SELECT jsonb_agg(x.premium_rate ORDER BY x.trade_date DESC) AS rates
   FROM (SELECT trade_date,CASE WHEN close>0 AND close<'Infinity'::numeric AND nav>0 AND nav<'Infinity'::numeric AND abs(premium_rate)<'Infinity'::numeric THEN premium_rate END AS premium_rate FROM fund_daily WHERE code=s.code AND trade_date<=s.trade_date
         ORDER BY trade_date DESC LIMIT 3) x
 ) r ON true
 ORDER BY m.category,s.code LIMIT $1
"#;

async fn read(db: &mut PgConnection, source: Source) -> Result<Artifact> {
    let mut tx = db.begin().await.map_err(|_| "begin failed")?;
    sqlx::raw_sql(
        "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY;
        SET LOCAL statement_timeout='5s'; SET LOCAL lock_timeout='500ms';",
    )
    .execute(&mut *tx)
    .await
    .map_err(|_| "read-only setup failed")?;
    let (generated_at, expected_close) = sqlx::query_as::<_, (DateTime<Utc>, Option<NaiveDate>)>(
        "SELECT now(),max(trade_date) FROM trade_calendar WHERE is_trading
        AND trade_date<=((now() AT TIME ZONE 'Asia/Shanghai')-interval '15 hours')::date",
    )
    .fetch_one(&mut *tx)
    .await
    .map_err(|_| "calendar unavailable")?;
    let expected_close = expected_close.ok_or("no known completed trading day")?;
    let rows = sqlx::query_as::<_, (String, Value, Option<Value>)>(PUBLIC_SQL)
        .bind((2 * MAX_ROWS + 1) as i64)
        .fetch_all(&mut *tx)
        .await
        .map_err(|_| "public snapshot query failed")?;
    tx.rollback().await.map_err(|_| "read transaction failed")?;
    let mut artifact = Artifact {
        version: FORMAT.into(),
        generated_at,
        expected_close,
        expires_at: expiry(expected_close),
        source,
        lof: vec![],
        etf: vec![],
    };
    for (category, item, rates) in rows {
        let mut r: Row = serde_json::from_value(item).map_err(|_| "invalid projection")?;
        let values: Vec<_> = rates
            .as_ref()
            .and_then(Value::as_array)
            .into_iter()
            .flatten()
            .map(Value::as_f64)
            .collect();
        r.avg_premium_3d = average_3d(&values);
        r.premium_rate = premium(r.price, r.nav);
        r.state = r.state(expected_close);
        match category.as_str() {
            "LOF" => artifact.lof.push(r),
            "ETF" => artifact.etf.push(r),
            _ => return Err("unknown board"),
        }
    }
    Ok(artifact)
}

async fn connect() -> Result<PgConnection> {
    PgConnection::connect(LOCAL)
        .await
        .map_err(|_| "isolated local PostgreSQL unavailable")
}

async fn benchmark(output: Option<&str>) -> Result<()> {
    let mut db = connect().await?;
    // Temporary tables belong only to this connection, including on failure.
    sqlx::raw_sql(r#"
    CREATE TEMP TABLE trade_calendar AS SELECT ((now() AT TIME ZONE 'Asia/Shanghai')-interval '15 hours')::date AS trade_date,true AS is_trading;
    CREATE TEMP TABLE fund_category AS SELECT lpad(i::text,6,'0') AS code,
      CASE WHEN i<=450 THEN 'LOF' ELSE 'ETF' END AS category FROM generate_series(1,2200) i;
    CREATE TEMP TABLE fund_snapshot AS
      SELECT code,'合成样本'||code AS name,'SH' AS market,'指数型-股票' AS fund_type,
      trade_date-CASE WHEN code::int%17=0 THEN 1 ELSE 0 END AS trade_date,
      1.1::numeric AS close,CASE WHEN code::int%11<>0 THEN 1.0::numeric END AS nav,
      10.0::numeric AS premium_rate,100::bigint AS volume,11000.0::numeric AS amount,
      2.0::numeric AS turnover_rate,0.5::numeric AS change_pct,code::int%31=0 AS is_suspended,
      CASE WHEN code::int%23=0 THEN 'suspended' ELSE 'open' END AS purchase_status,
      'excluded' AS internal_note
      FROM fund_category CROSS JOIN trade_calendar;
    CREATE TEMP TABLE fund_daily AS SELECT code,trade_date-i AS trade_date,trade_date-i AS nav_date,close,nav,premium_rate
       FROM fund_snapshot CROSS JOIN generate_series(0,2) i;
    CREATE UNIQUE INDEX ON fund_daily(code,trade_date);
    ANALYZE fund_daily;
    CREATE TEMP TABLE fund_fee(code text PRIMARY KEY,purchase_status text,fetched_at timestamptz);
    CREATE TEMP TABLE fund_holdings(code text PRIMARY KEY,report_date date);
    CREATE TEMP TABLE fund_est_nav(code text,trade_date date,snapshot_time timestamptz,nav numeric,
        est_nav numeric,est_change_pct numeric,PRIMARY KEY(code,trade_date,snapshot_time));
    CREATE TEMP VIEW fund_est_verified AS SELECT * FROM fund_est_nav WHERE false;
    CREATE TEMP TABLE ingest_point(kind text,code text,day date,observed timestamp,data jsonb,PRIMARY KEY(kind,code,day));
    CREATE TEMP TABLE ingest_health(checked_at timestamptz);
    CREATE TEMP TABLE ingest_task(slot timestamp);
    "#).execute(&mut db).await.map_err(|_|"temporary fixture failed")?;
    // Both comparison scripts run unchanged against the same temporary data.
    sqlx::raw_sql(include_str!("../reconcile.sql"))
        .execute(&mut db)
        .await
        .map_err(|_| "baseline reconciliation failed")?;
    sqlx::raw_sql(include_str!("../reconcile_worker.sql"))
        .execute(&mut db)
        .await
        .map_err(|_| "worker reconciliation failed")?;
    let mut timings = vec![];
    for i in 0..6 {
        let t = Instant::now();
        let snapshot = read(&mut db, Source::Synthetic).await?;
        let bytes = serde_json::to_vec(&snapshot).map_err(|_| "serialization failed")?;
        let written = t.elapsed();
        let parsed = decode(&bytes)?;
        parsed.validate(Utc::now())?;
        let elapsed = t.elapsed();
        if parsed.lof.len() + parsed.etf.len() != 2200 || bytes.windows(8).any(|s| s == b"excluded")
        {
            return Err("unexpected projection");
        }
        if i == 0 {
            parsed.report(bytes.len(), Utc::now())?;
            let mut altered =
                serde_json::to_value(&parsed).map_err(|_| "test serialization failed")?;
            altered["lof"][0]["unexpected"] = Value::Bool(true);
            if decode(&serde_json::to_vec(&altered).map_err(|_| "test serialization failed")?)
                .is_ok()
            {
                return Err("unexpected field accepted");
            }
            if parsed.valid_at(parsed.expires_at) {
                return Err("expiry boundary failed");
            }
            if let Some(file) = output {
                write_new(file, &bytes)?;
            }
            let mut invalid = parsed;
            invalid.etf[0].premium_rate = Some(-123.);
            if invalid.validate(Utc::now()).is_ok() {
                return Err("bad premium accepted");
            }
        } else {
            timings.push((elapsed.as_micros(), written.as_micros()))
        }
    }
    timings.sort();
    println!(
        "five warm runs total_us,read_and_encode_us={timings:?} median_total_us={}",
        timings[2].0
    );
    Ok(())
}
fn decode(bytes: &[u8]) -> Result<Artifact> {
    if bytes.len() > MAX_BYTES {
        return Err("file too large");
    }
    serde_json::from_slice(bytes).map_err(|_| "invalid format or unexpected field")
}
fn filename(s: &str) -> Result<&str> {
    if s.len() > 96
        || !s.ends_with(".json")
        || s.starts_with('.')
        || !s
            .bytes()
            .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'.' | b'-' | b'_'))
    {
        return Err("use a local .json filename only");
    }
    Ok(s)
}
fn write_new(path: &str, bytes: &[u8]) -> Result<()> {
    let mut file = OpenOptions::new()
        .write(true)
        .create_new(true)
        .open(path)
        .map_err(|_| "cannot create new file")?;
    file.write_all(bytes)
        .and_then(|_| file.sync_all())
        .map_err(|_| "write failed")
}
async fn run() -> Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.as_slice() {
        [] => {
            println!("snapshot disabled");
            Ok(())
        }
        [op] if op == "--bench" => benchmark(None).await,
        [op, path] if op == "--bench" => benchmark(Some(filename(path)?)).await,
        [op, path] if op == "--verify" => {
            let path = filename(path)?;
            if !std::fs::symlink_metadata(path).is_ok_and(|m| m.is_file()) {
                return Err("expected a regular file");
            }
            let mut bytes = vec![];
            std::fs::File::open(path)
                .map_err(|_| "open failed")?
                .take(MAX_BYTES as u64 + 1)
                .read_to_end(&mut bytes)
                .map_err(|_| "read failed")?;
            decode(&bytes)?.report(bytes.len(), Utc::now())
        }
        [op, path] if op == "--export" => {
            let path = filename(path)?;
            let mut db = connect().await?;
            let bytes = serde_json::to_vec(&read(&mut db, Source::LocalClosing).await?)
                .map_err(|_| "serialization failed")?;
            decode(&bytes)?.report(bytes.len(), Utc::now())?;
            write_new(path, &bytes)
        }
        _ => Err("expected --bench, --export FILE.json or --verify FILE.json"),
    }
}
#[tokio::main]
async fn main() -> std::process::ExitCode {
    match run().await {
        Ok(()) => std::process::ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("{e}");
            std::process::ExitCode::FAILURE
        }
    }
}
