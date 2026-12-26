//! Bounded offline maintenance. No implicit discovery, pruning or calendar generation.
use crate::{store, valid, worker, Frame, Job};
use chrono::{Datelike, NaiveDate, Weekday};
use serde::{Deserialize, Serialize};
use sqlx::{PgPool, Postgres, Transaction};
use std::{collections::BTreeSet, path::PathBuf, time::Duration};

type Result<T> = std::result::Result<T, &'static str>;
type Tx<'a> = Transaction<'a, Postgres>;
const DB: &str = "isolated batch transaction failed";

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Input {
    as_of: NaiveDate,
    #[serde(default)]
    calendar: Vec<Session>,
    #[serde(default, deserialize_with = "read_listings")]
    listings: Vec<Listing>,
    #[serde(default)]
    portfolios: Vec<Portfolio>,
    #[serde(default)]
    history: Vec<Daily>,
}
#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Session {
    trade_date: NaiveDate,
    is_trading: bool,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Listing {
    code: String,
    name: String,
    category: Option<String>,
    fund_type: Option<String>,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Portfolio {
    fund_code: String,
    report_date: NaiveDate,
    positions: Vec<Position>,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Position {
    asset_code: String,
    name: String,
    market: String,
    weight: f64,
}
#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Daily {
    code: String,
    trade_date: NaiveDate,
    open: f64,
    high: f64,
    low: f64,
    close: f64,
    volume: i64,
    amount: f64,
    nav: Option<f64>,
    nav_date: Option<NaiveDate>,
    turnover_rate: Option<f64>,
}

fn market(code: &str) -> Result<&'static str> {
    if !valid(code) {
        return Err("invalid code");
    }
    match &code[..2] {
        "15" | "16" | "18" => Ok("SZ"),
        "50" | "51" | "52" | "53" | "55" | "56" | "58" => Ok("SH"),
        _ => Err("not an eligible exchange code"),
    }
}
fn label(s: &str, max: usize) -> bool {
    !s.trim().is_empty() && !s.chars().any(char::is_control) && s.chars().count() <= max
}
fn classify(row: &Listing) -> Result<&'static str> {
    market(&row.code)?;
    let name = row.name.to_ascii_uppercase();
    if !label(&name, 100)
        || name.contains("货币")
        || row
            .fund_type
            .as_deref()
            .is_some_and(|s| !label(s, 20) || s.contains("货币"))
    {
        return Err("ineligible listing");
    }
    let named = if name.contains("LOF") {
        Some("LOF")
    } else if name.contains("REIT") {
        Some("REITs")
    } else if name.contains("ETF") {
        Some("ETF")
    } else {
        None
    };
    let explicit = match row.category.as_deref() {
        Some("ETF") => Some("ETF"),
        Some("LOF") => Some("LOF"),
        Some("REITs" | "不动产基金") => Some("REITs"),
        None => None,
        _ => return Err("unknown category"),
    };
    if explicit.is_some() && named.is_some() && named != explicit {
        return Err("classification conflict");
    }
    if let Some(category) = explicit.or(named) {
        return Ok(category);
    }
    if name.contains("现金") {
        return Err("ambiguous cash fund");
    }
    let c = &row.code;
    if matches!(&c[..3], "501" | "502" | "506") || c.starts_with("16") {
        Ok("LOF")
    } else if matches!(&c[..3], "508" | "180") {
        Ok("REITs")
    } else if matches!(&c[..2], "15" | "51" | "52" | "53" | "55" | "56" | "58") {
        Ok("ETF")
    } else {
        Err("ambiguous category")
    }
}
impl Input {
    fn check(&self) -> Result<()> {
        let n =
            self.calendar.len() + self.listings.len() + self.portfolios.len() + self.history.len();
        if self.as_of > worker::now().date()
            || n == 0
            || self.calendar.len() > 366
            || self.listings.len() > 50
            || self.portfolios.len() > 50
            || self.history.len() > 500
        {
            return Err("invalid batch limits");
        }
        for (i, s) in self.calendar.iter().enumerate() {
            if (i > 0 && self.calendar[i - 1].trade_date.succ_opt() != Some(s.trade_date))
                || (s.is_trading && matches!(s.trade_date.weekday(), Weekday::Sat | Weekday::Sun))
            {
                return Err("calendar must be consecutive and explicit");
            }
        }
        if let (Some(first), Some(last)) = (self.calendar.first(), self.calendar.last()) {
            if first.trade_date.ordinal() == 1
                && first.trade_date.year() == last.trade_date.year()
                && (last.trade_date.month(), last.trade_date.day()) == (12, 31)
                && !(200..=260).contains(&self.calendar.iter().filter(|s| s.is_trading).count())
            {
                return Err("unexpected annual trading day count");
            }
        }
        let mut codes = BTreeSet::new();
        for l in &self.listings {
            classify(l)?;
            if !codes.insert(&l.code) {
                return Err("duplicate listing");
            }
        }
        let mut reports = BTreeSet::new();
        for p in &self.portfolios {
            market(&p.fund_code)?;
            codes.insert(&p.fund_code);
            if !reports.insert((&p.fund_code, p.report_date))
                || p.report_date > self.as_of
                || p.positions.is_empty()
                || p.positions.len() > 10
            {
                return Err("invalid holdings report");
            }
            let mut assets = BTreeSet::new();
            let mut sum = 0.;
            for a in &p.positions {
                if !assets.insert(&a.asset_code)
                    || !label(&a.name, 100)
                    || !label(&a.asset_code, 12)
                    || !a
                        .asset_code
                        .bytes()
                        .all(|c| c.is_ascii_alphanumeric() || matches!(c, b'.' | b'-'))
                    || !matches!(a.market.as_str(), "SH" | "SZ" | "BJ" | "HK" | "US")
                    || !(0.0001..=100.).contains(&a.weight)
                {
                    return Err("invalid asset mapping");
                }
                sum += a.weight;
            }
            if sum > 100.05 {
                return Err("excess holdings weight");
            }
        }
        let mut dates = BTreeSet::new();
        for r in &self.history {
            market(&r.code)?;
            codes.insert(&r.code);
            if !dates.insert((&r.code, r.trade_date))
                || r.trade_date > self.as_of
                || (r.trade_date == worker::now().date()
                    && worker::now().time() < chrono::NaiveTime::from_hms_opt(15, 0, 0).unwrap())
                || ![r.open, r.high, r.low, r.close]
                    .iter()
                    .all(|v| (0.0001..1e8).contains(v))
                || r.high < r.open.max(r.close)
                || r.low > r.open.min(r.close)
                || r.volume < 0
                || !(0.0..1e14).contains(&r.amount)
                || r.nav.is_some() != r.nav_date.is_some()
                || r.nav_date.is_some_and(|d| d > r.trade_date)
                || r.nav.is_some_and(|n| !(0.0001..1e8).contains(&n))
                || r.turnover_rate.is_some_and(|x| !(0.0..1e6).contains(&x))
            {
                return Err("invalid historical row");
            }
        }
        if codes.len() > 50 {
            return Err("scope too large");
        }
        Ok(())
    }
}

async fn begin(pool: &PgPool) -> Result<Tx<'_>> {
    let mut tx = store::local_transaction(pool).await.map_err(|_| DB)?;
    sqlx::raw_sql("SET LOCAL statement_timeout='10s'; SET LOCAL lock_timeout='1s'; SET LOCAL work_mem='4MB'; SET LOCAL max_parallel_workers_per_gather=0; SELECT pg_advisory_xact_lock(707);")
        .execute(&mut *tx).await.map_err(|_|DB)?;
    Ok(tx)
}

async fn apply(pool: &PgPool, input: &Input) -> Result<u64> {
    input.check()?;
    let mut tx = begin(pool).await?;
    let mut writes = 0;
    if !input.calendar.is_empty() {
        let rows = sqlx::types::Json(&input.calendar);
        let conflict:bool=sqlx::query_scalar("SELECT EXISTS(SELECT FROM jsonb_to_recordset($1) x(trade_date date,is_trading bool)
             JOIN trade_calendar c USING(trade_date) WHERE c.is_trading IS DISTINCT FROM x.is_trading)")
             .bind(rows).fetch_one(&mut *tx).await.map_err(|_|DB)?;
        if conflict {
            return Err("calendar conflicts with existing evidence");
        }
        writes+=sqlx::query("INSERT INTO trade_calendar(trade_date,is_trading)
             SELECT * FROM jsonb_to_recordset($1) x(trade_date date,is_trading bool) ON CONFLICT DO NOTHING")
             .bind(rows).execute(&mut *tx).await.map_err(|_|DB)?.rows_affected();
    }
    let mut refresh = false;
    for row in &input.listings {
        let cat = classify(row)?;
        let exchange = market(&row.code)?;
        let conflict:bool=sqlx::query_scalar("SELECT EXISTS(SELECT FROM fund_info WHERE code=$1 AND
            (market<>$2 OR name LIKE '%货币%' OR fund_type LIKE '货币%')) OR EXISTS(SELECT FROM fund_category WHERE code=$1
            AND category IN ('LOF','ETF','REITs','场内货币基金') AND category<>$3 AND NOT EXISTS
            (SELECT FROM fund_category WHERE code=$1 AND category=$3))")
            .bind(&row.code).bind(exchange).bind(cat).fetch_one(&mut *tx).await.map_err(|_|DB)?;
        if conflict {
            return Err("existing classification requires review");
        }
        let added=sqlx::query("INSERT INTO fund_info(code,name,market,fund_type) VALUES($1,$2,$3,$4) ON CONFLICT DO NOTHING")
            .bind(&row.code).bind(&row.name).bind(exchange).bind(row.fund_type.as_deref().unwrap_or(cat)).execute(&mut *tx).await.map_err(|_|DB)?.rows_affected()
            +sqlx::query("INSERT INTO fund_category(code,category) VALUES($1,$2) ON CONFLICT DO NOTHING")
            .bind(&row.code).bind(cat).execute(&mut *tx).await.map_err(|_|DB)?.rows_affected();
        writes += added;
        refresh |= added > 0;
        writes+=sqlx::query("INSERT INTO fund_code_list AS l(code,name,market,last_seen) VALUES($1,$2,$3,$4)
            ON CONFLICT(code) DO UPDATE SET name=excluded.name,last_seen=excluded.last_seen,updated_at=now()
            WHERE l.last_seen<excluded.last_seen AND l.market=excluded.market")
            .bind(&row.code).bind(&row.name).bind(exchange).bind(input.as_of).execute(&mut *tx).await.map_err(|_|DB)?.rows_affected();
    }
    for p in &input.portfolios {
        let eligible:bool=sqlx::query_scalar("SELECT EXISTS(SELECT FROM fund_info i JOIN fund_category c USING(code)
            WHERE code=$1 AND c.category IN ('LOF','ETF') AND i.name NOT LIKE '%货币%' AND coalesce(i.fund_type,'') NOT LIKE '货币%')")
            .bind(&p.fund_code).fetch_one(&mut *tx).await.map_err(|_|DB)?;
        if !eligible {
            return Err("unknown portfolio");
        }
        for a in &p.positions {
            writes+=sqlx::query("INSERT INTO asset_master(code,name,market,asset_type) VALUES($1,$2,$3,'stock') ON CONFLICT DO NOTHING")
                .bind(&a.asset_code).bind(&a.name).bind(&a.market).execute(&mut *tx).await.map_err(|_|DB)?.rows_affected();
            let matches: bool =
                sqlx::query_scalar("SELECT market=$2 FROM asset_master WHERE code=$1")
                    .bind(&a.asset_code)
                    .bind(&a.market)
                    .fetch_one(&mut *tx)
                    .await
                    .map_err(|_| DB)?;
            if !matches {
                return Err("asset market conflict");
            }
            writes+=sqlx::query("INSERT INTO fund_asset_map(fund_code,asset_code,report_date,weight) VALUES($1,$2,$3,$4::float8::numeric) ON CONFLICT DO NOTHING")
                .bind(&p.fund_code).bind(&a.asset_code).bind(p.report_date).bind(a.weight).execute(&mut *tx).await.map_err(|_|DB)?.rows_affected();
            let same:bool=sqlx::query_scalar("SELECT weight=round($4::float8::numeric,4) FROM fund_asset_map WHERE fund_code=$1 AND asset_code=$2 AND report_date=$3")
                .bind(&p.fund_code).bind(&a.asset_code).bind(p.report_date).bind(a.weight).fetch_one(&mut *tx).await.map_err(|_|DB)?;
            if !same {
                return Err("conflicting portfolio weight");
            }
        }
        let n: i64 = sqlx::query_scalar(
            "SELECT count(*) FROM fund_asset_map WHERE fund_code=$1 AND report_date=$2",
        )
        .bind(&p.fund_code)
        .bind(p.report_date)
        .fetch_one(&mut *tx)
        .await
        .map_err(|_| DB)?;
        if n as usize != p.positions.len() {
            return Err("incomplete portfolio report");
        }
    }
    if !input.history.is_empty() {
        let (accepted, changed): (i64, i64) = sqlx::query_as(include_str!("history.sql"))
            .bind(sqlx::types::Json(&input.history))
            .fetch_one(&mut *tx)
            .await
            .map_err(|_| DB)?;
        if accepted as usize != input.history.len() {
            return Err(
                "history requires known trading day, eligible code and matching prior values",
            );
        }
        writes += changed as u64;
        refresh |= changed > 0;
    }
    if refresh {
        sqlx::query("REFRESH MATERIALIZED VIEW CONCURRENTLY fund_snapshot")
            .execute(&mut *tx)
            .await
            .map_err(|_| DB)?;
    }
    tx.commit().await.map_err(|_| DB)?;
    Ok(writes)
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Recovery {
    job: Job,
    codes: Vec<String>,
    frame: Frame,
}

async fn recover(pool: &PgPool, mut input: Recovery, at: chrono::NaiveDateTime) -> Result<u64> {
    let source = input.frame.beijing();
    let due = worker::slot(source);
    if source > at
        || at - source > chrono::Duration::hours(24)
        || input.codes.is_empty()
        || input.codes.len() > 50
    {
        return Err("out of recovery window");
    }
    input.codes.sort();
    if input.codes.windows(2).any(|w| w[0] == w[1]) || !input.codes.iter().all(|c| valid(c)) {
        return Err("invalid scope");
    }
    let mut tx = begin(pool).await?;
    let day = if input.job == Job::Archive {
        due.date().pred_opt().ok_or("invalid date")?
    } else {
        due.date()
    };
    let open: bool =
        sqlx::query_scalar("SELECT is_trading FROM trade_calendar WHERE trade_date=$1 FOR SHARE")
            .bind(day)
            .fetch_one(&mut *tx)
            .await
            .map_err(|_| "missing calendar")?;
    let eligible = match input.job {
        Job::Quote | Job::Nav | Job::Bar => crate::remote::scheduled(input.job, due, open),
        Job::Archive => {
            open && due.time() == chrono::NaiveTime::from_hms_opt(8, 30, 0).unwrap()
                && source == due
        }
        _ => false,
    };
    if !eligible {
        return Err("job not due");
    }
    let done: bool = sqlx::query_scalar(
        "SELECT EXISTS(SELECT FROM ingest_task WHERE job=$1 AND scope=$2 AND slot=$3)",
    )
    .bind(input.job.name())
    .bind(&input.codes)
    .bind(due)
    .fetch_one(&mut *tx)
    .await
    .map_err(|_| DB)?;
    if done {
        tx.rollback().await.map_err(|_| DB)?;
        return Ok(0);
    }
    let pending:bool=sqlx::query_scalar("SELECT EXISTS(SELECT FROM ingest_failure WHERE job=$1 AND scope=$2 AND slot=$3 AND resolved_at IS NULL)")
        .bind(input.job.name()).bind(&input.codes).bind(due).fetch_one(&mut *tx).await.map_err(|_|DB)?;
    if !pending {
        return Err("no matching failed job");
    }
    crate::vendor::validate_fresh(&input.frame, input.job, &input.codes)
        .map_err(|_| "stale recovery input")?;
    let report = store::persist(tx, input.frame, Some((input.job, &input.codes)))
        .await
        .map_err(|_| DB)?;
    Ok(report.staged + report.daily)
}

pub async fn run(mode: &str, path: PathBuf) -> Result<()> {
    let recovery = mode == "--recover-slot";
    if !matches!(mode, "--check-batch" | "--apply-batch" | "--recover-slot") {
        return Err("unsupported mode");
    }
    let mut batch = None;
    let mut replay = None;
    if recovery {
        replay = Some(
            worker::read_json::<Recovery>(path, 1024 * 1024)
                .map_err(|_| "invalid recovery file")?,
        );
    } else {
        let input =
            worker::read_json::<Input>(path, 1024 * 1024).map_err(|_| "invalid batch file")?;
        input.check()?;
        println!(
            "calendar={} listings={} portfolios={} history={}",
            input.calendar.len(),
            input.listings.len(),
            input.portfolios.len(),
            input.history.len()
        );
        if mode == "--check-batch" {
            return Ok(());
        }
        batch = Some(input);
    }
    let pool = store::single_connection()
        .await
        .map_err(|_| "isolated database unavailable")?;
    let work = async {
        if let Some(input) = batch {
            apply(&pool, &input).await
        } else if let Some(input) = replay {
            recover(&pool, input, worker::now()).await
        } else {
            Err("missing input")
        }
    };
    let result = tokio::select! {
        _=worker::shutdown()=>Err("interrupted; verify completion before retry"),
        value=tokio::time::timeout(Duration::from_secs(30),work)=>value.unwrap_or(Err("timeout; verify completion before retry"))
    };
    pool.close().await;
    println!("committed_changes={}", result?);
    Ok(())
}

// Accept only selected public fields from a supplied page, never follow embedded links.
fn read_listings<'de, D: serde::Deserializer<'de>>(
    d: D,
) -> std::result::Result<Vec<Listing>, D::Error> {
    use serde::de::Error;
    #[derive(Deserialize)]
    #[serde(untagged, deny_unknown_fields)]
    enum PublicRow {
        Normal(Listing),
        Shenzhen {
            sys_key: String,
            jjlb: String,
            jjjcurl: String,
        },
        Shanghai {
            f12: String,
            f14: String,
        },
    }
    fn param<'a>(s: &'a str, key: &str) -> Option<&'a str> {
        s.split(['?', '&', '\'', '"'])
            .find_map(|v| v.strip_prefix(key))
            .filter(|s| !s.is_empty() && !s.contains('%'))
    }
    Vec::<PublicRow>::deserialize(d)?
        .into_iter()
        .map(|item| {
            Ok(match item {
                PublicRow::Normal(l) => l,
                PublicRow::Shenzhen {
                    sys_key,
                    jjlb,
                    jjjcurl,
                } => {
                    let code = param(&sys_key, "code=")
                        .filter(|s| s.starts_with('1'))
                        .ok_or_else(|| D::Error::custom("invalid Shenzhen identifier"))?;
                    let name = param(&jjjcurl, "name=")
                        .ok_or_else(|| D::Error::custom("decoded Shenzhen name required"))?;
                    Listing {
                        code: code.into(),
                        name: name.into(),
                        category: Some(jjlb.trim().into()),
                        fund_type: None,
                    }
                }
                PublicRow::Shanghai { f12, f14 } => {
                    let category = match f12.get(..3) {
                        Some("501" | "502" | "506") => "LOF",
                        Some("508") => "REITs",
                        _ => return Err(D::Error::custom("unconfirmed Shanghai segment")),
                    };
                    Listing {
                        code: f12,
                        name: f14,
                        category: Some(category.into()),
                        fund_type: None,
                    }
                }
            })
        })
        .collect()
}

#[cfg(test)]
#[path = "maintenance_tests.rs"]
mod tests;
