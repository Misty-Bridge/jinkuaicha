mod assets;
mod data;
pub mod math;
mod profit;
mod queue;
mod supplement;
use axum::{
    extract::{rejection::QueryRejection, Path, Query, State},
    http::StatusCode,
    response::IntoResponse,
    routing::{get, post},
    Json, Router,
};
use chrono::{NaiveDate, Utc};
use serde::Deserialize;
use serde_json::{json, Value};
use sqlx::PgPool;
use std::{collections::HashMap, sync::Arc};

#[derive(Clone, Default)]
pub struct Feed {
    /// Only publish validated, fresh quotes. Empty is the closing snapshot.
    pub quotes: HashMap<String, math::Quote>,
    pub trading: bool,
}
#[derive(Clone)]
struct Market {
    pool: Option<PgPool>,
    database_feed: bool,
    queue: queue::Queue,
    updates: data::Updates,
    feed: Arc<dyn Fn() -> Arc<Feed> + Send + Sync>,
}

pub fn router(pool: Option<PgPool>) -> Router {
    routes(pool, true, || Arc::new(Feed::default()))
}
pub fn with_feed(
    pool: Option<PgPool>,
    feed: impl Fn() -> Arc<Feed> + Send + Sync + 'static,
) -> Router {
    routes(pool, false, feed)
}
fn routes(
    pool: Option<PgPool>,
    database_feed: bool,
    feed: impl Fn() -> Arc<Feed> + Send + Sync + 'static,
) -> Router {
    Router::new()
        .route("/api/v1/data/fund/{code}", get(data::fund))
        .route("/api/v1/data/asset/{code}", get(data::asset))
        .route("/api/v1/data/batch", get(data::batch))
        .route("/api/v1/stream", get(data::stream))
        .route("/api/v1/assets", get(assets::list))
        .route("/api/v1/assets/{code}", get(assets::detail))
        .route("/api/v1/assets/{code}/funds", get(assets::funds))
        .route("/api/v1/assets/{code}/chart", get(assets::chart))
        .route("/api/v1/funds", get(list))
        .route(
            "/api/v1/funds/query",
            post(selection).layer(axum::extract::DefaultBodyLimit::max(64 * 1024)),
        )
        .route("/api/v1/funds/batch", get(batch))
        .route("/api/v1/funds/rankings", get(rankings))
        .route("/api/v1/funds/{code}", get(detail))
        .route("/api/v1/funds/{code}/holdings", get(supplement::holdings))
        .route("/api/v1/funds/{code}/est_nav", get(supplement::estimate))
        .route("/api/v1/funds/{code}/profit", get(profit::profit))
        .route("/api/v1/funds/{code}/chart", get(chart))
        .with_state(Market {
            pool,
            database_feed,
            queue: Default::default(),
            updates: Default::default(),
            feed: Arc::new(feed),
        })
}

#[derive(Deserialize, Default)]
struct Params {
    #[serde(skip)]
    selection: Option<Vec<String>>,
    show_suspended: Option<bool>,
    show_unpurchasable: Option<bool>,
    show_missing_premium: Option<bool>,
    codes: Option<String>,
    page: Option<u32>,
    size: Option<u32>,
    sort: Option<String>,
    order: Option<String>,
    search: Option<String>,
    fund_type: Option<String>,
    filter_mode: Option<String>,
    premium_min: Option<f64>,
    premium_max: Option<f64>,
    amount_max: Option<f64>,
    turnover_min: Option<f64>,
    amount_min: Option<f64>,
}
type Failure = (StatusCode, Json<Value>);
type Reply = Result<Json<Value>, Failure>;
fn fail(status: StatusCode, msg: &str) -> Failure {
    (status, Json(json!({"code":status.as_u16(),"message":msg})))
}
fn bad() -> Failure {
    fail(StatusCode::UNPROCESSABLE_ENTITY, "invalid parameters")
}
fn unavailable() -> Failure {
    fail(StatusCode::SERVICE_UNAVAILABLE, "service unavailable")
}
fn success(data: impl serde::Serialize) -> Json<Value> {
    Json(json!({"code":0,"message":"success","data":data}))
}

fn code6(code: String) -> Result<String, Failure> {
    if code.is_empty() || code.len() > 6 || !code.bytes().all(|c| c.is_ascii_digit()) {
        return Err(bad());
    }
    Ok(format!("{code:0>6}"))
}

// The client supplies only public instruments already in its selection. No
// account lookup, server-side selection storage, cursor or request logging.
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Selection {
    codes: Vec<String>,
    page: Option<u32>,
    size: Option<u32>,
    sort: Option<String>,
    order: Option<String>,
    search: Option<String>,
    fund_type: Option<String>,
    premium_min: Option<f64>,
    premium_max: Option<f64>,
    amount_min: Option<f64>,
    amount_max: Option<f64>,
    turnover_min: Option<f64>,
    show_suspended: Option<bool>,
    show_unpurchasable: Option<bool>,
    show_missing_premium: Option<bool>,
}
async fn selection(
    State(m): State<Market>,
    uri: axum::http::Uri,
    input: Result<Json<Selection>, axum::extract::rejection::JsonRejection>,
) -> impl IntoResponse {
    let result = async {
        if uri.query().is_some() {
            return Err(bad());
        }
        let Json(mut s) = input.map_err(|e| match e.status() {
            StatusCode::PAYLOAD_TOO_LARGE => {
                fail(StatusCode::PAYLOAD_TOO_LARGE, "request too large")
            }
            StatusCode::UNSUPPORTED_MEDIA_TYPE => {
                fail(StatusCode::UNSUPPORTED_MEDIA_TYPE, "JSON required")
            }
            _ => bad(),
        })?;
        if !(1..=5000).contains(&s.codes.len())
            || s.codes
                .iter()
                .any(|k| k.len() != 6 || !k.bytes().all(|b| b.is_ascii_digit()))
        {
            return Err(bad());
        }
        s.codes.sort_unstable();
        s.codes.dedup();
        let params = Params {
            selection: Some(s.codes),
            page: s.page,
            size: s.size,
            sort: s.sort,
            order: s.order,
            search: s.search,
            fund_type: s.fund_type,
            premium_min: s.premium_min,
            premium_max: s.premium_max,
            amount_min: s.amount_min,
            amount_max: s.amount_max,
            turnover_min: s.turnover_min,
            show_suspended: s.show_suspended,
            show_unpurchasable: s.show_unpurchasable,
            show_missing_premium: s.show_missing_premium,
            ..Default::default()
        };
        fetch(m, params, None).await
    }
    .await;
    (
        [(axum::http::header::CACHE_CONTROL, "private, no-store")],
        result,
    )
}

async fn list(
    State(m): State<Market>,
    axum::extract::RawQuery(raw): axum::extract::RawQuery,
    q: Result<Query<Params>, QueryRejection>,
) -> Reply {
    let q = q.map_err(|_| bad())?.0;
    if m.database_feed && q.codes.is_none() && q.search.is_none() {
        match m.queue.join(raw.unwrap_or_default()) {
            queue::Slot::Leader(mut leader) => {
                let result = read(m, q, None, Some(&mut leader)).await;
                leader.publish(&result);
                return result;
            }
            queue::Slot::Wait(rx) => {
                if let Ok(result) = rx.await {
                    return result;
                }
            }
            queue::Slot::Direct => {}
        }
    }
    fetch(m, q, None).await
}
async fn detail(State(m): State<Market>, Path(code): Path<String>) -> Reply {
    fetch(m, Params::default(), Some(code6(code)?)).await
}
fn codes(raw: &str, limit: usize) -> Result<Vec<String>, Failure> {
    let values = raw
        .split(',')
        .map(str::trim)
        .filter(|s| !s.is_empty())
        .take(limit + 1)
        .map(|s| code6(s.to_owned()))
        .collect::<Result<Vec<_>, _>>()?;
    if values.len() > limit {
        return Err(bad());
    }
    Ok(values)
}
#[derive(Deserialize)]
struct Batch {
    codes: String,
}
async fn batch(State(m): State<Market>, q: Result<Query<Batch>, QueryRejection>) -> Reply {
    let input = q.map_err(|_| bad())?.codes.clone();
    codes(&input, 50)?;
    let mut response = fetch(
        m,
        Params {
            codes: Some(input),
            show_suspended: Some(true),
            show_unpurchasable: Some(true),
            show_missing_premium: Some(true),
            ..Default::default()
        },
        None,
    )
    .await?;
    response.0.as_object_mut().unwrap().remove("meta");
    Ok(response)
}
async fn rankings(State(m): State<Market>) -> Reply {
    fetch(
        m,
        Params {
            sort: Some("premium_rate".into()),
            ..Default::default()
        },
        None,
    )
    .await
}
const SORT: &[&str] = &[
    "est_nav",
    "est_premium_rate",
    "premium_rate",
    "close",
    "amount",
    "turnover_rate",
    "change_pct",
    "nav",
    "volume",
    "float_share",
    "aum",
    "code",
    "name",
];
const EXTRA: &[&str] = &[
    "category",
    "suspension_status",
    "purchase_status",
    "float_share",
    "is_suspended",
];

fn statement(q: &Params, cols: &[String], detail: bool) -> String {
    let available = |k: &str| cols.iter().any(|c| c == k);
    let sort = q
        .sort
        .as_deref()
        .filter(|k| SORT.contains(k) && (*k != "float_share" || available(k)))
        .unwrap_or("amount");
    let dir = if q
        .order
        .as_deref()
        .unwrap_or("desc")
        .eq_ignore_ascii_case("desc")
    {
        "DESC"
    } else {
        "ASC"
    };
    let optional = EXTRA
        .iter()
        .filter(|k| available(k))
        .map(|k| format!("s.{k},"))
        .collect::<String>();
    let mut visibility = if !detail && !q.show_suspended.unwrap_or(false) {
        let flag = if available("is_suspended") {
            "s.is_suspended"
        } else {
            "NULL"
        };
        let status = if available("suspension_status") {
            "s.suspension_status='suspended'"
        } else {
            "NULL"
        };
        format!("NOT coalesce(rt.suspended,{flag},{status},false) AND")
    } else {
        String::new()
    };
    // Old homepage removed null premium, halted and explicitly blocked rows
    // before counting. Unknown status and a genuine zero rate remain visible.
    if !detail && !q.show_unpurchasable.unwrap_or(false) && available("purchase_status") {
        visibility.push_str(" s.purchase_status IS DISTINCT FROM 'suspended' AND");
    }
    if !detail && !q.show_missing_premium.unwrap_or(false) {
        visibility.push_str(" (s.premium_rate IS NOT NULL OR (s.nav>0 AND coalesce(rt.price,s.close) IS NOT NULL)) AND");
    }
    include_str!("list.sql")
        .replace("/*suspension*/", &visibility)
        .replace(
            "/*membership*/",
            if q.search.is_none() && matches!(q.filter_mode.as_deref(), Some("lof" | "etf")) {
                "s.code IN (SELECT fc.code FROM fund_category fc WHERE fc.category=$7)"
            } else {
                "EXISTS (SELECT FROM fund_category fc WHERE fc.code=s.code AND fc.category=$7)"
            },
        )
        .replace("/*sort*/", &format!("{sort} {dir}"))
        .replace("/*optional*/", &optional)
        .replace(
            "/*sort_aum*/",
            if sort == "aum" {
                ",(SELECT i.aum FROM fund_info i WHERE i.code=s.code) AS aum"
            } else {
                ""
            },
        )
        .replace(
            "/*detail*/",
            if detail {
                include_str!("detail.sql")
            } else {
                ""
            },
        )
}

#[derive(Default)]
struct Sources {
    price: bool,
    estimate: bool,
}

// A historical slice can predate the worker's eligibility checks. Do not
// display an incomplete domestic-only estimate for a known overseas portfolio.
const LEGACY_GUARD: &str = r#"
 AND EXISTS (
   SELECT FROM fund_info fi WHERE fi.code=__CODE__
   AND EXISTS (SELECT FROM fund_holdings h WHERE h.code=fi.code
       AND h.report_date BETWEEN (__DAY__)-200 AND (__DAY__)
       AND jsonb_typeof(h.holdings)='array' AND h.holdings<>'[]'::jsonb)
   AND upper(concat_ws(' ',fi.name,fi.fund_type,to_jsonb(fi)->>'index_code')) !~
       '(QDII|海外|全球|美股|纳斯达克|标普|港股|恒生|恒指|香港|中概|日经|日本|越南|印度|德国|法国|欧洲|东南亚)'
   AND NOT EXISTS (
      SELECT FROM fund_asset_map fm LEFT JOIN asset_master a ON a.code=fm.asset_code
      WHERE fm.fund_code=fi.code
      AND fm.report_date=(SELECT max(report_date) FROM fund_asset_map WHERE fund_code=fi.code)
      AND NOT coalesce(
        (upper(trim(a.market))='SH' AND fm.asset_code ~ '^(sh)?6[0-9]{5}$') OR
        (upper(trim(a.market))='SZ' AND fm.asset_code ~ '^(sz)?[03][0-9]{5}$'), false)
   )
 )
"#;
const CAN_ESTIMATE:&str="EXISTS (SELECT FROM pg_attribute WHERE attrelid=to_regclass('fund_est_verified')
    AND has_table_privilege(attrelid,'SELECT') AND attname='snapshot_time' AND attnum>0 AND NOT attisdropped)
    AND NOT EXISTS (SELECT FROM unnest(ARRAY['fund_info','fund_holdings','fund_asset_map','asset_master']) t(rel)
        WHERE NOT coalesce(has_table_privilege(to_regclass(rel),'SELECT'),false))";

impl Sources {
    async fn detect(m: &Market, pool: &PgPool) -> Result<Self, Failure> {
        if !m.database_feed {
            return Ok(Self::default());
        }
        let check=format!("SELECT coalesce(has_table_privilege(to_regclass('ingest_point'),'SELECT'),false),{CAN_ESTIMATE}");
        let (price, estimate) = sqlx::query_as::<_, (bool, bool)>(&check)
            .fetch_one(pool)
            .await
            .map_err(|_| unavailable())?;
        Ok(Self { price, estimate })
    }

    fn joins(&self) -> String {
        if !self.price && !self.estimate {
            return String::new();
        }
        let (calendar, rest) = include_str!("overlay.sql")
            .split_once("/*price*/")
            .expect("price marker");
        let (quote, estimate) = rest.split_once("/*estimate*/").expect("estimate marker");
        let mut sql = calendar.to_owned();
        if self.price {
            sql.push_str(quote)
        }
        if self.estimate {
            sql.push_str(
                &estimate.replace(
                    "/*guard*/",
                    &LEGACY_GUARD
                        .replace("__CODE__", "s.code")
                        .replace("__DAY__", "x.trade_date"),
                ),
            )
        }
        sql
    }

    fn apply(mut self, mut sql: String, sort: Option<&str>) -> String {
        // Only estimate sorts need the slice before LIMIT. Filtering still sees
        // live prices, suspensions and amounts in the same statement snapshot.
        if self.estimate && !matches!(sort, Some("est_nav" | "est_premium_rate")) {
            let late = Sources {
                price: false,
                estimate: true,
            };
            sql = sql
                .replace("/*page_source*/", ",to_jsonb(ev) AS _est")
                .replace("/*page_joins*/", &late.joins());
            self.estimate = false;
        }
        let price = if self.price {
            "qt.price"
        } else {
            "NULL::numeric"
        };
        let nav = if self.estimate {
            "ev.est_nav"
        } else {
            "NULL::numeric"
        };
        let amount = if self.price {
            "OR qt.amount >= $10::text::numeric"
        } else {
            ""
        };
        let mut fields = String::new();
        if self.price {
            fields.push_str("to_jsonb(qt) AS _qt,")
        }
        if self.estimate {
            fields.push_str("to_jsonb(ev) AS _est,")
        }
        sql.replace("/*overlay*/", &self.joins())
            .replace("/*source*/", &fields)
            .replace("/*live_amount*/", amount)
            .replace(
                "rt.suspended",
                if self.price {
                    "qt.suspended"
                } else {
                    "NULL::boolean"
                },
            )
            .replace("rt.est_nav", nav)
            .replace("rt.price", price)
    }
}

// Injected quotes have no atomic per-slice evidence.
fn checked_feed(m: &Market) -> Arc<Feed> {
    let mut feed = (m.feed)();
    if feed.quotes.values().any(|q| {
        q.estimate.is_some()
            || q.estimate_time.is_some()
            || q.price.is_some_and(|p| !math::valid_price(&p))
    }) {
        for q in Arc::make_mut(&mut feed).quotes.values_mut() {
            q.price = q.price.filter(math::valid_price);
            q.estimate = None;
            q.estimate_time = None;
        }
    }
    feed
}

fn point(row: &mut Value) -> math::Quote {
    let qt = row
        .as_object_mut()
        .and_then(|r| r.remove("_qt"))
        .unwrap_or_default();
    let ev = row
        .as_object_mut()
        .and_then(|r| r.remove("_est"))
        .unwrap_or_default();
    row["price_time"] = qt["price_time"].clone();
    let estimate = ev["est_nav"]
        .as_f64()
        .zip(ev["nav"].as_f64())
        .map(|(nav, base)| math::Estimate {
            nav,
            base,
            coverage: ev["coverage"].as_f64().unwrap_or_default(),
            change_pct: ev["est_change_pct"].as_f64().unwrap_or_default(),
        });
    math::Quote {
        price: qt["price"].as_f64(),
        amount: qt["amount"].as_f64(),
        volume: qt["volume"].as_i64(),
        change_pct: qt["change_pct"].as_f64(),
        turnover_rate: qt["turnover_rate"].as_f64(),
        estimate,
        estimate_time: ev["est_nav_time"].as_str().map(str::to_owned),
        suspended: qt["suspended"].as_bool(),
    }
}

#[cfg(test)]
mod perf;
async fn fetch(m: Market, q: Params, code: Option<String>) -> Reply {
    read(m, q, code, None).await
}

async fn read(
    m: Market,
    mut q: Params,
    code: Option<String>,
    leader: Option<&mut queue::Leader>,
) -> Reply {
    let page = q.page.unwrap_or(1);
    let size = q.size.unwrap_or(50);
    if page == 0
        || !(1..=100).contains(&size)
        || [
            q.premium_min,
            q.premium_max,
            q.amount_min,
            q.amount_max,
            q.turnover_min,
        ]
        .into_iter()
        .flatten()
        .any(|v| !v.is_finite())
    {
        return Err(bad());
    }
    let subset = match q.selection.take() {
        Some(keys) => Some(keys),
        None => q.codes.as_deref().map(|s| codes(s, 100)).transpose()?,
    };
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let category = match q.filter_mode.as_deref() {
        Some("lof") => Some("LOF"),
        Some("etf") => Some("ETF"),
        Some("watchlist") => return Err(fail(StatusCode::UNAUTHORIZED, "authentication required")),
        _ => None,
    };
    let feed = checked_feed(&m);
    let eligible: Vec<&str> = feed
        .quotes
        .iter()
        .filter(|(_, v)| matches!((q.amount_min,v.amount),(Some(min),Some(a)) if a>=min))
        .map(|(k, _)| k.as_str())
        .collect();
    let capabilities = if m.database_feed {
        format!("coalesce(has_table_privilege(to_regclass('ingest_point'),'SELECT'),false),{CAN_ESTIMATE}")
    } else {
        "false,false".to_owned()
    };
    let probe=format!("SELECT ARRAY(SELECT attname::text FROM pg_attribute WHERE attrelid='fund_snapshot'::regclass AND attnum>0 AND NOT attisdropped),{capabilities}");
    let mut conn = pool.acquire().await.map_err(|_| unavailable())?;
    let (cols, price, estimate) = sqlx::query_as::<_, (Vec<String>, bool, bool)>(&probe)
        .fetch_one(&mut *conn)
        .await
        .map_err(|_| unavailable())?;
    if let Some(leader) = leader {
        leader.seal();
    }
    let mut overlay = Vec::new();
    if !q.show_suspended.unwrap_or(false)
        || !q.show_missing_premium.unwrap_or(false)
        || matches!(q.sort.as_deref(), Some("est_nav" | "est_premium_rate"))
    {
        for (code, v) in &feed.quotes {
            let nav = v
                .estimate
                .filter(|e| e.meaningful() && e.nav > 0.)
                .map(|e| e.nav);
            overlay
                .push(json!({"code":code,"suspended":v.suspended,"price":v.price,"est_nav":nav}));
        }
    }
    let mut sql = statement(&q, &cols, code.is_some());
    if m.database_feed {
        sql = Sources { price, estimate }.apply(sql, q.sort.as_deref());
    } else if overlay.is_empty() {
        sql = sql
            .replace("rt.suspended", "NULL::boolean")
            .replace("rt.est_nav", "NULL::numeric")
            .replace("rt.price", "NULL::numeric");
    } else {
        sql=sql.replace("/*overlay*/","LEFT JOIN jsonb_to_recordset($14::jsonb) rt(code text,price numeric,est_nav numeric,suspended boolean) ON rt.code=s.code");
    }
    if code.is_none() {
        sql=sql.replace("/*calendar*/","'latest_trading_date',(SELECT max(trade_date) FROM trade_calendar WHERE is_trading AND trade_date <= (now() AT TIME ZONE 'Asia/Shanghai')::date),");
    }
    let query = sqlx::query_as::<_, (i64, Value, Option<Value>)>(&sql)
        .bind(q.search.filter(|s| !s.is_empty()).map(|s| format!("%{s}%")))
        .bind(q.fund_type.filter(|s| !s.is_empty()))
        .bind(q.premium_min.map(|n| n.to_string()))
        .bind(q.premium_max.map(|n| n.to_string()))
        .bind(q.amount_max.map(|n| n.to_string()))
        .bind(q.turnover_min.map(|n| n.to_string()))
        .bind(category)
        .bind(&code)
        .bind(eligible)
        .bind(q.amount_min.map(|n| n.to_string()))
        .bind(i64::from(size))
        .bind(i64::from(page - 1) * i64::from(size))
        .bind(subset);
    let query = if overlay.is_empty() {
        query
    } else {
        query.bind(Value::Array(overlay))
    };
    #[cfg(test)]
    let db_start = std::time::Instant::now();
    let rows = query
        .fetch_all(&mut *conn)
        .await
        .map_err(|_| unavailable())?;
    drop(conn);
    #[cfg(test)]
    let db_elapsed = db_start.elapsed().as_micros();
    let total = rows.first().map_or(0, |r| r.0);
    let mut live = false;
    let mut kpi = rows.first().map(|r| r.1.clone()).unwrap_or_default();
    let mut data = Vec::with_capacity(rows.len());
    for mut row in rows.into_iter().filter_map(|r| r.2) {
        let db_quote = point(&mut row);
        let quote = row["code"]
            .as_str()
            .and_then(|c| feed.quotes.get(c))
            .unwrap_or(&db_quote);
        live |= quote.price.is_some();
        if code.is_some() {
            profit::attach_premium(&mut row, quote.price);
        }
        math::normalize(&mut row, quote);
        row["price_source"] = json!(if quote.price.is_some() {
            if m.database_feed {
                "qt"
            } else {
                "feed"
            }
        } else if row["price"].is_null() {
            "missing"
        } else {
            "snapshot"
        });
        row["est_source"] = if row["est_nav"].is_null() {
            Value::Null
        } else if m.database_feed {
            json!("slice")
        } else {
            json!("feed")
        };
        if code.is_some() {
            supplement::weights(&mut row);
        }
        data.push(row);
    }
    #[cfg(test)]
    perf::record(
        &sql,
        db_elapsed,
        db_start.elapsed().as_micros() - db_elapsed,
    );
    if code.is_some() {
        return data
            .pop()
            .map(success)
            .ok_or_else(|| fail(StatusCode::NOT_FOUND, "fund not found"));
    }
    let latest = kpi
        .as_object_mut()
        .and_then(|o| o.remove("latest_trading_date"));

    let mut out = success(data);
    out.0["meta"] = json!({"kpi":kpi,"page":page,"size":size,"total":total,"total_pages":(total+i64::from(size)-1)/i64::from(size),
        "data_timestamp":Utc::now(),"data_type":if (m.database_feed||feed.trading) && live {"realtime"}else{"closing"},
        "latest_trading_date":latest,"realtime_available":live});
    Ok(out)
}

#[derive(Deserialize)]
struct Days {
    days: Option<i32>,
}
async fn chart(
    State(m): State<Market>,
    Path(code): Path<String>,
    q: Result<Query<Days>, QueryRejection>,
) -> Reply {
    let days = q.map_err(|_| bad())?.days.unwrap_or(30);
    if !(1..=365).contains(&days) {
        return Err(bad());
    }
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let has_slices = sqlx::query_scalar::<_, bool>(&format!("SELECT {CAN_ESTIMATE}"))
        .fetch_one(pool)
        .await
        .map_err(|_| unavailable())?;
    let sql = if has_slices {
        include_str!("chart.sql").replace(
            "/*guard*/",
            &LEGACY_GUARD
                .replace("__CODE__", "$1")
                .replace("__DAY__", "s.date"),
        )
    } else {
        // Legacy daily-only schema. Never invent a snapshot time.
        let (series, _) = include_str!("chart.sql")
            .split_once("SELECT to_jsonb(s)")
            .ok_or_else(unavailable)?;
        format!("{series} SELECT to_jsonb(s) FROM series s ORDER BY s.date")
    };
    let mut rows = sqlx::query_scalar::<_, Value>(&sql)
        .bind(code6(code)?)
        .bind(days)
        .fetch_all(pool)
        .await
        .map_err(|_| unavailable())?;
    for row in &mut rows {
        math::history(row)
    }
    Ok(success(rows))
}
