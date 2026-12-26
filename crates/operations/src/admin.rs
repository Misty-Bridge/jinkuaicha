use super::*;
use axum::extract::rejection::QueryRejection;

#[derive(Deserialize)]
pub(super) struct Params {
    code: Option<String>,
    limit: Option<i64>,
}

pub(super) async fn diagnostics(State(s): State<Ops>, h: HeaderMap) -> Reply {
    s.admin(&h).await?;
    let db = s.db()?;
    sqlx::query("SELECT 1").execute(db).await?;
    ok(json!({"database":"ok","redis":"unavailable","queue":"unavailable","outbound":false}))
}
pub(super) async fn monitor(State(s): State<Ops>, h: HeaderMap) -> Reply {
    s.admin(&h).await?;
    let db = s.db()?;
    ok(json!({"database":{"connections":db.size(),"idle":db.num_idle()},"outbound":false}))
}
pub(super) async fn diagnose(
    State(s): State<Ops>,
    h: HeaderMap,
    Path(kind): Path<String>,
    q: Result<Query<Params>, QueryRejection>,
) -> Reply {
    s.admin(&h).await?;
    match kind.as_str() {
        "db" => diagnostics(State(s), h).await,
        "fund" => {
            let code = q
                .map_err(|_| BAD)?
                .0
                .code
                .filter(|c| code_valid(c))
                .ok_or(BAD)?;
            let statement="SELECT jsonb_build_object('code',code,'trade_date',trade_date,'has_nav',nav IS NOT NULL) FROM public.fund_snapshot WHERE code=$1";
            let source = if s.projected {
                statement.replace("public.fund_snapshot", "jkc_ops.fund_projection")
            } else {
                statement.to_owned()
            };
            let row = sqlx::query_scalar::<_, Value>(&source)
                .bind(code)
                .fetch_optional(s.db()?)
                .await?
                .ok_or(MISSING)?;
            ok(row)
        }
        "redis" | "fetcher" | "queue" => Err(OFFLINE),
        _ => Err(MISSING),
    }
}
pub(super) async fn audit(
    State(s): State<Ops>,
    h: HeaderMap,
    q: Result<Query<Params>, QueryRejection>,
) -> Reply {
    s.admin(&h).await?;
    let limit = q.map_err(|_| BAD)?.limit.unwrap_or(50);
    if !(1..=100).contains(&limit) {
        return Err(BAD);
    }
    let rows = sqlx::query_scalar::<_, Value>(
        "SELECT jsonb_build_object('id',id,'action',action,'status',status,'created_at',created_at) FROM jkc_ops.audit ORDER BY id DESC LIMIT $1",
    )
    .bind(limit)
    .fetch_all(s.db()?)
    .await?;
    ok(rows)
}
async fn record(db: &PgPool, actor: Uuid, action: &str, status: &str) -> Result<(), Error> {
    sqlx::query("INSERT INTO jkc_ops.audit(actor,action,status) VALUES($1,$2,$3)")
        .bind(actor)
        .bind(action)
        .bind(status)
        .execute(db)
        .await?;
    Ok(())
}
pub(super) async fn cache(State(s): State<Ops>, h: HeaderMap) -> Reply {
    let actor = s.admin(&h).await?;
    if s.projected {
        return Err(OFFLINE);
    }
    record(s.db()?, actor, "cache-clear", "unavailable").await?;
    Err(OFFLINE)
}
pub(super) async fn refresh(State(s): State<Ops>, h: HeaderMap) -> Reply {
    let actor = s.admin(&h).await?;
    if s.projected {
        return Err(OFFLINE);
    }
    let db = s.db()?;
    if !s.refresh {
        record(db, actor, "mv-refresh", "unavailable").await?;
        return Err(OFFLINE);
    }
    record(db, actor, "mv-refresh", "started").await?;
    let mut tx = db.begin().await?;
    sqlx::query("SET LOCAL statement_timeout = '10s'")
        .execute(&mut *tx)
        .await?;
    sqlx::query("SET LOCAL lock_timeout = '1s'")
        .execute(&mut *tx)
        .await?;
    if sqlx::query("REFRESH MATERIALIZED VIEW CONCURRENTLY public.fund_snapshot")
        .execute(&mut *tx)
        .await
        .is_err()
    {
        tx.rollback().await?;
        record(db, actor, "mv-refresh", "failed").await?;
        return Err(OFFLINE);
    }
    sqlx::query("INSERT INTO jkc_ops.audit(actor,action,status) VALUES($1,'mv-refresh','ok')")
        .bind(actor)
        .execute(&mut *tx)
        .await?;
    tx.commit().await?;
    ok(json!({"refreshed":true}))
}
