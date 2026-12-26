use super::*;
use axum::response::{
    sse::{Event, KeepAlive},
    IntoResponse, Sse,
};
use chrono::Duration as DaysDelta;
use futures_util::stream;
use std::{
    convert::Infallible,
    time::{Duration, Instant},
};
use tokio::sync::{Mutex, Semaphore};

const FUND: &[&str] = &[
    "trade_date",
    "open",
    "high",
    "low",
    "close",
    "volume",
    "amount",
    "nav",
    "nav_date",
    "premium_rate",
    "turnover_rate",
    "change_pct",
    "float_share",
    "total_share",
    "nav_type",
    "data_source",
    "fetch_batch_id",
];
const ASSET: &[&str] = &[
    "trade_date",
    "open",
    "high",
    "low",
    "close",
    "volume",
    "amount",
];

#[derive(Deserialize)]
pub(super) struct Daily {
    fields: Option<String>,
    from_date: Option<NaiveDate>,
    to_date: Option<NaiveDate>,
    codes: Option<String>,
    page: Option<u32>,
    limit: Option<u32>,
}
type DailyQuery = Result<Query<Daily>, QueryRejection>;
pub(super) async fn fund(
    State(m): State<Market>,
    Path(code): Path<String>,
    q: DailyQuery,
) -> Reply {
    history(m, q, Some(code6(code)?), false).await
}
pub(super) async fn asset(
    State(m): State<Market>,
    Path(code): Path<String>,
    q: DailyQuery,
) -> Reply {
    history(m, q, Some(code), true).await
}
pub(super) async fn batch(State(m): State<Market>, q: DailyQuery) -> Reply {
    history(m, q, None, false).await
}

async fn history(m: Market, q: DailyQuery, code: Option<String>, asset: bool) -> Reply {
    let Query(q) = q.map_err(|_| bad())?;
    let page = q.page.unwrap_or(1);
    let limit = q.limit.unwrap_or(60);
    if page == 0 || !(1..=100).contains(&limit) {
        return Err(bad());
    }
    let subset = match &code {
        Some(k) => vec![k.clone()],
        None => codes(q.codes.as_deref().ok_or_else(bad)?, 20)?,
    };
    if subset.is_empty() {
        return Err(bad());
    }
    let today = (Utc::now() + DaysDelta::hours(8)).date_naive();
    let mut to = q.to_date.unwrap_or(today).min(today);
    let mut from = q
        .from_date
        .unwrap_or_else(|| to.checked_sub_signed(DaysDelta::days(60)).unwrap_or(to))
        .min(today);
    if from > to {
        std::mem::swap(&mut from, &mut to)
    }
    let (table, allowed) = if asset {
        ("asset_daily", ASSET)
    } else {
        ("fund_daily", FUND)
    };
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let columns=sqlx::query_scalar::<_,String>("SELECT attname::text FROM pg_attribute WHERE attrelid=to_regclass($1) AND attnum>0 AND NOT attisdropped")
        .bind(table).fetch_all(pool).await.map_err(|_|unavailable())?;
    let mut wanted: Vec<_> = q
        .fields
        .as_deref()
        .unwrap_or_default()
        .split(',')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .collect();
    if wanted.is_empty() {
        wanted.extend_from_slice(allowed)
    }
    let mut fields = vec!["trade_date"];
    let mut ignored = vec![];
    for k in wanted {
        if allowed.contains(&k) && columns.iter().any(|c| c == k) {
            if !fields.contains(&k) {
                fields.push(k)
            }
        } else {
            ignored.push(k)
        }
    }
    let select = fields.iter().map(|&field|match field {
        "open"|"high"|"low"|"close"|"nav"=>format!("CASE WHEN {field}>0 AND {field}<'Infinity'::numeric THEN {field} END AS {field}"),
        "premium_rate" if columns.iter().any(|c|c=="close") && columns.iter().any(|c|c=="nav")=>"CASE WHEN close>0 AND close<'Infinity'::numeric AND nav>0 AND nav<'Infinity'::numeric AND abs(premium_rate)<'Infinity'::numeric THEN premium_rate END AS premium_rate".to_owned(),
        "premium_rate"=>"NULL::numeric AS premium_rate".to_owned(),
        _=>field.to_owned()
    }).collect::<Vec<_>>().join(",");
    // Count using the same snapshot, including pages beyond the end.
    let sql=format!("WITH matches AS NOT MATERIALIZED (
        SELECT code,{select} FROM {table} WHERE code=ANY($1::text[]) AND trade_date BETWEEN $2 AND $3)
        SELECT (SELECT count(*) FROM matches),coalesce(jsonb_agg(to_jsonb(p) ORDER BY code,trade_date),'[]')
        FROM (SELECT * FROM matches ORDER BY code,trade_date LIMIT $4 OFFSET $5) p");
    let (total, mut data) = sqlx::query_as::<_, (i64, Value)>(&sql)
        .bind(&subset)
        .bind(from)
        .bind(to)
        .bind(i64::from(limit))
        .bind(i64::from(page - 1) * i64::from(limit))
        .fetch_one(pool)
        .await
        .map_err(|_| unavailable())?;
    let rows = data.as_array_mut().ok_or_else(unavailable)?;
    let mut meta = json!({"from_date":from,"to_date":to,"count":rows.len(),"ignored_fields":ignored,
        "total":total,"page":page,"limit":limit,"total_pages":(total+i64::from(limit)-1)/i64::from(limit)});
    if let Some(k) = code {
        meta["code"] = json!(k);
        for row in rows {
            if let Some(o) = row.as_object_mut() {
                o.remove("code");
            }
        }
    } else {
        meta["codes"] = json!(subset)
    }
    Ok(Json(
        json!({"code":0,"message":"success","data":data,"meta":meta}),
    ))
}

#[derive(Clone)]
pub(super) struct Updates {
    slots: Arc<Semaphore>,
    version: Arc<Mutex<Option<(Instant, Value)>>>,
}
impl Default for Updates {
    fn default() -> Self {
        Self {
            slots: Arc::new(Semaphore::new(32)),
            version: Arc::default(),
        }
    }
}
async fn version(m: &Market) -> Result<Value, Failure> {
    // All connections share one short-lived cached poll, no connection is held while sleeping.
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let mut cached = m.updates.version.lock().await;
    if let Some((time, value)) = cached.as_ref() {
        if time.elapsed() < Duration::from_secs(10) {
            return Ok(value.clone());
        }
    }
    let sources = Sources::detect(m, pool).await?;
    let price = if sources.price {
        "count(qt.price),max(qt.price_time),sum(extract(epoch FROM qt.price_time))"
    } else {
        "NULL"
    };
    let est = if sources.estimate {
        "count(ev.est_nav),max(ev.est_nav_time),sum(extract(epoch FROM ev.est_nav_time))"
    } else {
        "NULL"
    };
    let sql=format!("SELECT jsonb_build_array(count(*),max(s.trade_date),sum(s.close),sum(s.nav),sum(s.amount),{price},{est})
        FROM fund_snapshot s {}",sources.joins());
    let now = sqlx::query_scalar::<_, Value>(&sql)
        .fetch_one(pool)
        .await
        .map_err(|_| unavailable())?;
    *cached = Some((Instant::now(), now.clone()));
    Ok(now)
}

pub(super) async fn stream(State(m): State<Market>) -> Result<impl IntoResponse, Failure> {
    let slot = m
        .updates
        .slots
        .clone()
        .try_acquire_owned()
        .map_err(|_| fail(StatusCode::TOO_MANY_REQUESTS, "stream limit"))?;
    let initial = version(&m).await?;
    let events = stream::unfold(
        (m, slot, initial, 0_u8),
        |(m, permit, prev, n)| async move {
            if n >= 12 {
                return None;
            }
            let (kind, next) = if n == 0 {
                ("ready", prev)
            } else {
                tokio::time::sleep(Duration::from_secs(10)).await;
                let current = version(&m).await.ok()?;
                (
                    if current == prev {
                        "heartbeat"
                    } else {
                        "market"
                    },
                    current,
                )
            };
            let event = Event::default()
                .event(kind)
                .retry(Duration::from_secs(5))
                .data(json!({"changed":kind=="market","at":Utc::now()}).to_string());
            Some((Ok::<_, Infallible>(event), (m, permit, next, n + 1)))
        },
    );
    Ok((
        [("cache-control", "no-store"), ("x-accel-buffering", "no")],
        Sse::new(events).keep_alive(KeepAlive::default()),
    ))
}
