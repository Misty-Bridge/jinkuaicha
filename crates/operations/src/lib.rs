//! Optional authenticated alerts and fixed administrative operations.
use axum::{
    extract::{rejection::JsonRejection, Path, Query, State},
    http::{HeaderMap, StatusCode},
    response::{IntoResponse, Response},
    routing::{delete, get, post, put},
    Json, Router,
};
use jkc_identity::{authenticate, require_admin};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use sqlx::PgPool;
use uuid::Uuid;

mod admin;
mod evaluate;
pub use evaluate::{evaluate_batch, evaluate_page, evaluate_projection, Evaluation};

#[derive(Clone)]
struct Ops {
    pool: Option<PgPool>,
    refresh: bool,
    projected: bool,
}
impl Ops {
    fn db(&self) -> Result<&PgPool, Error> {
        self.pool.as_ref().ok_or(OFFLINE)
    }
    async fn owner(&self, headers: &HeaderMap) -> Result<Uuid, Error> {
        authenticate(self.db()?, headers)
            .await
            .map(|x| x.id)
            .map_err(|e| Error(e.status()))
    }
    async fn admin(&self, headers: &HeaderMap) -> Result<Uuid, Error> {
        require_admin(self.db()?, headers)
            .await
            .map(|x| x.id)
            .map_err(|e| Error(e.status()))
    }
}

pub fn router(pool: Option<PgPool>) -> Router {
    configured_router(pool, false)
}

pub fn configured_router(pool: Option<PgPool>, refresh: bool) -> Router {
    routes(pool, refresh, false)
}
pub fn modules_router(pool: Option<PgPool>) -> Router {
    routes(pool, false, true)
}
fn routes(pool: Option<PgPool>, refresh: bool, projected: bool) -> Router {
    Router::new()
        .route("/api/v1/alerts", get(list).post(create))
        .route("/api/v1/alerts/{id}", delete(remove))
        .route("/api/v1/alerts/{id}/toggle", put(toggle))
        .route("/api/v1/diagnostics", get(admin::diagnostics))
        .route("/api/v1/admin/monitor", get(admin::monitor))
        .route("/api/v1/admin/diagnose/{kind}", get(admin::diagnose))
        .route("/api/v1/admin/audit-log", get(admin::audit))
        .route("/api/v1/admin/ops/mv-refresh", post(admin::refresh))
        .route("/api/v1/admin/ops/cache-clear", post(admin::cache))
        .with_state(Ops {
            pool,
            refresh,
            projected,
        })
}

#[derive(Debug)]
struct Error(StatusCode);
const BAD: Error = Error(StatusCode::BAD_REQUEST);
const MISSING: Error = Error(StatusCode::NOT_FOUND);
const OFFLINE: Error = Error(StatusCode::SERVICE_UNAVAILABLE);
impl From<sqlx::Error> for Error {
    fn from(_: sqlx::Error) -> Self {
        OFFLINE
    }
}
impl IntoResponse for Error {
    fn into_response(self) -> Response {
        let status = self.0;
        (status, Json(json!({"code":status.as_u16(),"message":status.canonical_reason().unwrap_or("error").to_ascii_lowercase()}))).into_response()
    }
}
type Reply = Result<Json<Value>, Error>;
fn ok(data: impl Serialize) -> Reply {
    Ok(Json(json!({"code":0,"message":"success","data":data})))
}
fn code_valid(code: &str) -> bool {
    code.len() == 6 && code.bytes().all(|b| b.is_ascii_digit())
}
fn id(raw: String) -> Result<i64, Error> {
    raw.parse::<i64>().ok().filter(|id| *id > 0).ok_or(BAD)
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct NewAlert {
    name: String,
    fund_code: Option<String>,
    condition: evaluate::Condition,
    email: Option<String>,
    is_active: Option<bool>,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Toggle {
    is_active: bool,
}

async fn list(State(s): State<Ops>, h: HeaderMap) -> Reply {
    let owner = s.owner(&h).await?;
    let rows=sqlx::query_scalar::<_,Value>("SELECT to_jsonb(a)-'owner_id' FROM jkc_ops.alerts a WHERE owner_id=$1 ORDER BY id DESC LIMIT 100")
        .bind(owner).fetch_all(s.db()?).await?;
    ok(rows)
}
async fn create(
    State(s): State<Ops>,
    h: HeaderMap,
    body: Result<Json<NewAlert>, JsonRejection>,
) -> Reply {
    let owner = s.owner(&h).await?;
    let Json(input) = body.map_err(|_| BAD)?;
    let name = input.name.trim();
    if name.is_empty()
        || name.chars().count() > 80
        || input.fund_code.as_deref().is_some_and(|c| !code_valid(c))
        || !input.condition.valid()
    {
        return Err(BAD);
    }
    if input.email.is_some_and(|v| !v.trim().is_empty()) {
        return Err(OFFLINE);
    }
    let mut tx = s.db()?.begin().await?;
    // Serialize per-owner quotas without granting UPDATE on identity records.
    sqlx::query("SELECT pg_advisory_xact_lock(hashtextextended($1::uuid::text,48119))")
        .bind(owner)
        .execute(&mut *tx)
        .await?;
    sqlx::query("SELECT id FROM jkc_identity.accounts WHERE id=$1 AND state='active'")
        .bind(owner)
        .fetch_one(&mut *tx)
        .await?;
    let row = sqlx::query_scalar::<_, Value>(
        "INSERT INTO jkc_ops.alerts AS a(owner_id,name,fund_code,condition,is_active)
        SELECT $1,$2,$3,$4,$5 WHERE (SELECT count(*) FROM jkc_ops.alerts WHERE owner_id=$1)<100
        RETURNING to_jsonb(a)-'owner_id'",
    )
    .bind(owner)
    .bind(name)
    .bind(input.fund_code)
    .bind(json!(input.condition))
    .bind(input.is_active.unwrap_or(true))
    .fetch_optional(&mut *tx)
    .await?
    .ok_or(Error(StatusCode::CONFLICT))?;
    tx.commit().await?;
    ok(row)
}
async fn toggle(
    State(s): State<Ops>,
    h: HeaderMap,
    Path(raw): Path<String>,
    body: Result<Json<Toggle>, JsonRejection>,
) -> Reply {
    let owner = s.owner(&h).await?;
    let row=sqlx::query_scalar::<_,Value>("UPDATE jkc_ops.alerts AS a SET is_active=$1,updated_at=now() WHERE owner_id=$2 AND id=$3 RETURNING to_jsonb(a)-'owner_id'")
        .bind(body.map_err(|_| BAD)?.is_active).bind(owner).bind(id(raw)?)
        .fetch_optional(s.db()?).await?.ok_or(MISSING)?;
    ok(row)
}
async fn remove(State(s): State<Ops>, h: HeaderMap, Path(raw): Path<String>) -> Reply {
    let owner = s.owner(&h).await?;
    let n = sqlx::query("DELETE FROM jkc_ops.alerts WHERE owner_id=$1 AND id=$2")
        .bind(owner)
        .bind(id(raw)?)
        .execute(s.db()?)
        .await?
        .rows_affected();
    if n == 0 {
        return Err(MISSING);
    }
    ok(json!({"deleted":true}))
}
