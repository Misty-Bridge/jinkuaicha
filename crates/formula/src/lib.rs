pub mod engine;
use axum::{
    extract::{
        rejection::{JsonRejection, QueryRejection},
        DefaultBodyLimit, Path, Query, Request, State,
    },
    http::StatusCode,
    middleware::{self, Next},
    response::{IntoResponse, Response},
    routing::{get, put},
    Extension, Json, Router,
};
use serde::{Deserialize, Deserializer};
use serde_json::{json, Value};
use sqlx::{PgPool, Postgres, Transaction};
use uuid::Uuid;

#[derive(Clone)]
struct Owner {
    db: PgPool,
    id: Uuid,
}
pub fn router(pool: Option<PgPool>) -> Router {
    Router::new()
        .route("/api/v1/formulas", get(list).post(create))
        .route("/api/v1/formulas/{id}", get(one).put(update).delete(remove))
        .route("/api/v1/formulas/groups", get(groups).post(new_group))
        .route(
            "/api/v1/formulas/groups/{id}",
            put(edit_group).delete(remove_group),
        )
        .layer(DefaultBodyLimit::max(16384))
        .layer(middleware::from_fn_with_state(pool, verify))
}

async fn verify(State(pool): State<Option<PgPool>>, mut request: Request, next: Next) -> Response {
    let Some(db) = pool else {
        return Error::Database.into_response();
    };
    let who = match jkc_identity::authenticate(&db, request.headers()).await {
        Ok(p) => p,
        Err(e) => return e.into_response(),
    };
    request.extensions_mut().insert(Owner { db, id: who.id });
    next.run(request).await
}

enum Error {
    Invalid,
    Missing,
    Conflict,
    Database,
    Expression(engine::Error),
}
impl From<sqlx::Error> for Error {
    fn from(e: sqlx::Error) -> Self {
        match e.as_database_error().and_then(|e| e.code()).as_deref() {
            Some("23505" | "23503" | "40001" | "40P01") => Self::Conflict,
            Some("23514" | "22001") => Self::Invalid,
            _ => Self::Database,
        }
    }
}
impl IntoResponse for Error {
    fn into_response(self) -> Response {
        let (status, message) = match self {
            Self::Invalid => (StatusCode::UNPROCESSABLE_ENTITY, "invalid parameters"),
            Self::Missing => (StatusCode::NOT_FOUND, "not found"),
            Self::Conflict | Self::Expression(engine::Error::Duplicate) => {
                (StatusCode::CONFLICT, "version or name conflict")
            }
            Self::Database => (StatusCode::SERVICE_UNAVAILABLE, "service unavailable"),
            Self::Expression(e) => (
                StatusCode::UNPROCESSABLE_ENTITY,
                match e {
                    engine::Error::Cycle => "circular reference",
                    engine::Error::Budget => "formula limit exceeded",
                    engine::Error::Unknown => "unknown name",
                    _ => "invalid expression",
                },
            ),
        };
        (
            status,
            Json(json!({"code":status.as_u16(),"message":message})),
        )
            .into_response()
    }
}
type Reply = Result<Json<Value>, Error>;
type Input<T> = Result<Json<T>, JsonRejection>;
fn ok(data: impl serde::Serialize) -> Reply {
    Ok(Json(json!({"code":0,"message":"success","data":data})))
}
fn id(s: String) -> Result<i64, Error> {
    s.parse::<i64>()
        .ok()
        .filter(|x| *x > 0)
        .ok_or(Error::Invalid)
}

// Distinguish an omitted property from an explicit null on patch.
fn nullable<'de, T: Deserialize<'de>, D: Deserializer<'de>>(
    d: D,
) -> Result<Option<Option<T>>, D::Error> {
    Option::deserialize(d).map(Some)
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Formula {
    name: Option<String>,
    expression: Option<String>,
    sort_order: Option<i32>,
    #[serde(default, deserialize_with = "nullable")]
    description: Option<Option<String>>,
    #[serde(default, deserialize_with = "nullable")]
    group_id: Option<Option<i64>>,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Group {
    name: String,
    sort_order: Option<i32>,
    #[serde(default, deserialize_with = "nullable")]
    description: Option<Option<String>>,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Version {
    version: i64,
}

impl Owner {
    async fn lock(&self) -> Result<Transaction<'_, Postgres>, Error> {
        let mut tx = self.db.begin().await?;
        sqlx::query("SELECT pg_advisory_xact_lock(hashtextextended($1, 41004))")
            .bind(self.id.to_string())
            .execute(&mut *tx)
            .await?;
        Ok(tx)
    }
    async fn validate(&self, tx: &mut Transaction<'_, Postgres>) -> Result<(), Error> {
        let rows = sqlx::query_as::<_, (String, String)>(
            "SELECT name,expression FROM jkc_formula.formulas WHERE user_id=$1 LIMIT 11",
        )
        .bind(self.id)
        .fetch_all(&mut **tx)
        .await?;
        engine::Program::compile(&rows).map_err(Error::Expression)?;
        Ok(())
    }
}
async fn list(Extension(o): Extension<Owner>) -> Reply {
    ok(sqlx::query_scalar::<_,Value>("SELECT to_jsonb(f)-'user_id' FROM jkc_formula.formulas f WHERE user_id=$1 ORDER BY sort_order,id LIMIT 10")
        .bind(o.id).fetch_all(&o.db).await?)
}
async fn groups(Extension(o): Extension<Owner>) -> Reply {
    ok(sqlx::query_scalar::<_,Value>("SELECT to_jsonb(g)-'user_id' FROM jkc_formula.groups g WHERE user_id=$1 ORDER BY sort_order,id LIMIT 100")
        .bind(o.id).fetch_all(&o.db).await?)
}
async fn one(Extension(o): Extension<Owner>, Path(key): Path<String>) -> Reply {
    ok(sqlx::query_scalar::<_, Value>(
        "SELECT to_jsonb(f)-'user_id' FROM jkc_formula.formulas f WHERE user_id=$1 AND id=$2",
    )
    .bind(o.id)
    .bind(id(key)?)
    .fetch_optional(&o.db)
    .await?
    .ok_or(Error::Missing)?)
}
async fn create(Extension(o): Extension<Owner>, input: Input<Formula>) -> Reply {
    save(o, input.map_err(|_| Error::Invalid)?.0, None).await
}
async fn update(
    Extension(o): Extension<Owner>,
    Path(key): Path<String>,
    q: Result<Query<Version>, QueryRejection>,
    input: Input<Formula>,
) -> Reply {
    let version = q.map_err(|_| Error::Invalid)?.version;
    if version < 1 {
        return Err(Error::Invalid);
    }
    save(
        o,
        input.map_err(|_| Error::Invalid)?.0,
        Some((id(key)?, version)),
    )
    .await
}
async fn save(o: Owner, f: Formula, target: Option<(i64, i64)>) -> Reply {
    let name = f.name.as_deref().map(str::trim);
    if name.is_none()
        && f.expression.is_none()
        && f.group_id.is_none()
        && f.description.is_none()
        && f.sort_order.is_none()
    {
        return Err(Error::Invalid);
    }
    let mut tx = o.lock().await?;
    if let Some(Some(g)) = f.group_id {
        sqlx::query("SELECT id FROM jkc_formula.groups WHERE user_id=$1 AND id=$2")
            .bind(o.id)
            .bind(g)
            .fetch_optional(&mut *tx)
            .await?
            .ok_or(Error::Missing)?;
    }
    let data = if let Some((key, version)) = target {
        let actual = sqlx::query_scalar::<_, i64>(
            "SELECT version FROM jkc_formula.formulas WHERE user_id=$1 AND id=$2",
        )
        .bind(o.id)
        .bind(key)
        .fetch_optional(&mut *tx)
        .await?
        .ok_or(Error::Missing)?;
        if actual != version {
            return Err(Error::Conflict);
        }
        sqlx::query_scalar::<_,Value>("UPDATE jkc_formula.formulas AS f SET name=coalesce($4,name),
          expression=coalesce($5,expression),sort_order=coalesce($6,sort_order),
          description=CASE WHEN $7 THEN $8 ELSE description END,
          group_id=CASE WHEN $9 THEN $10 ELSE group_id END,version=version+1,updated_at=clock_timestamp()
          WHERE user_id=$1 AND id=$2 AND version=$3 RETURNING to_jsonb(f)-'user_id'")
          .bind(o.id).bind(key).bind(version).bind(name).bind(f.expression).bind(f.sort_order)
          .bind(f.description.is_some()).bind(f.description.flatten()).bind(f.group_id.is_some()).bind(f.group_id.flatten())
          .fetch_optional(&mut *tx).await?.ok_or(Error::Conflict)?
    } else {
        sqlx::query_scalar::<_,Value>("INSERT INTO jkc_formula.formulas AS f(user_id,name,expression,description,group_id,sort_order)
            VALUES($1,$2,$3,$4,$5,$6) RETURNING to_jsonb(f)-'user_id'")
            .bind(o.id).bind(name.ok_or(Error::Invalid)?).bind(f.expression.ok_or(Error::Invalid)?)
            .bind(f.description.flatten()).bind(f.group_id.flatten()).bind(f.sort_order.unwrap_or_default())
            .fetch_one(&mut *tx).await?
    };
    o.validate(&mut tx).await?;
    tx.commit().await?;
    ok(data)
}
async fn remove(Extension(o): Extension<Owner>, Path(key): Path<String>) -> Reply {
    let mut tx = o.lock().await?;
    sqlx::query("DELETE FROM jkc_formula.formulas WHERE user_id=$1 AND id=$2 RETURNING id")
        .bind(o.id)
        .bind(id(key)?)
        .fetch_optional(&mut *tx)
        .await?
        .ok_or(Error::Missing)?;
    o.validate(&mut tx).await?;
    tx.commit().await?;
    ok(json!({"deleted":true}))
}
async fn new_group(Extension(o): Extension<Owner>, input: Input<Group>) -> Reply {
    save_group(o, input.map_err(|_| Error::Invalid)?.0, None).await
}
async fn edit_group(
    Extension(o): Extension<Owner>,
    Path(key): Path<String>,
    input: Input<Group>,
) -> Reply {
    save_group(o, input.map_err(|_| Error::Invalid)?.0, Some(id(key)?)).await
}
async fn save_group(o: Owner, g: Group, key: Option<i64>) -> Reply {
    let mut tx = o.lock().await?;
    let name = g.name.trim();
    let data = if let Some(key) = key {
        sqlx::query_scalar::<_, Value>(
            "UPDATE jkc_formula.groups AS g SET name=$3,sort_order=coalesce($4,sort_order),
          description=CASE WHEN $5 THEN $6 ELSE description END,updated_at=clock_timestamp()
          WHERE user_id=$1 AND id=$2 RETURNING to_jsonb(g)-'user_id'",
        )
        .bind(o.id)
        .bind(key)
        .bind(name)
        .bind(g.sort_order)
        .bind(g.description.is_some())
        .bind(g.description.flatten())
        .fetch_optional(&mut *tx)
        .await?
        .ok_or(Error::Missing)?
    } else {
        sqlx::query_scalar::<_, Value>(
            "INSERT INTO jkc_formula.groups AS g(user_id,name,description,sort_order)
          SELECT $1,$2,$3,$4 WHERE (SELECT count(*) FROM jkc_formula.groups WHERE user_id=$1)<100
          RETURNING to_jsonb(g)-'user_id'",
        )
        .bind(o.id)
        .bind(name)
        .bind(g.description.flatten())
        .bind(g.sort_order.unwrap_or_default())
        .fetch_optional(&mut *tx)
        .await?
        .ok_or(Error::Invalid)?
    };
    tx.commit().await?;
    ok(data)
}
async fn remove_group(Extension(o): Extension<Owner>, Path(key): Path<String>) -> Reply {
    let key = id(key)?;
    let mut tx = o.lock().await?;
    sqlx::query("UPDATE jkc_formula.formulas SET group_id=NULL,version=version+1,updated_at=clock_timestamp()
        WHERE user_id=$1 AND group_id=$2").bind(o.id).bind(key).execute(&mut *tx).await?;
    sqlx::query("DELETE FROM jkc_formula.groups WHERE user_id=$1 AND id=$2 RETURNING id")
        .bind(o.id)
        .bind(key)
        .fetch_optional(&mut *tx)
        .await?
        .ok_or(Error::Missing)?;
    tx.commit().await?;
    ok(json!({"deleted":true}))
}
