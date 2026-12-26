use super::*;
use axum::extract::Query;

type Tx<'a> = sqlx::Transaction<'a, sqlx::Postgres>;
const FORBIDDEN: Failure = Failure(StatusCode::FORBIDDEN);
const CONFLICT: Failure = Failure(StatusCode::CONFLICT);

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Page {
    after: Option<Uuid>,
}

pub(super) async fn users(
    State(app): State<App>,
    h: HeaderMap,
    page: Result<Query<Page>, axum::extract::rejection::QueryRejection>,
) -> Reply {
    let db = app.db()?;
    require_admin(db, &h).await?;
    let after = page.map_err(|_| BAD)?.after;
    let rows:Vec<Value>=sqlx::query_scalar("SELECT jsonb_build_object('id',a.id,'role',a.role,'state',CASE WHEN c.account_id IS NOT NULL THEN 'closed' ELSE a.state END,'nickname',a.nickname)
 FROM jkc_identity.accounts a LEFT JOIN jkc_identity.account_closures c ON c.account_id=a.id
 WHERE $1::uuid IS NULL OR a.id>$1 ORDER BY a.id LIMIT 50")
 .bind(after).fetch_all(db).await?;
    ok(Value::Array(rows))
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Manage {
    action: Action,
    current_password: String,
}
#[derive(Deserialize, Clone, Copy)]
#[serde(rename_all = "snake_case")]
enum Action {
    Ban,
    Unban,
    Promote,
    Demote,
    Revoke,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Closure {
    current_password: String,
    confirm: bool,
}

async fn validate<'a>(
    db: &'a PgPool,
    h: &HeaderMap,
    pw: String,
    admin: bool,
) -> Result<(Tx<'a>, Uuid), Failure> {
    let u = if admin {
        require_admin(db, h).await?
    } else {
        authenticate(db, h).await?
    };
    let stored: String = sqlx::query_scalar(
        "SELECT password_hash FROM jkc_identity.accounts WHERE id=$1 AND state='active'",
    )
    .bind(u.id)
    .fetch_optional(db)
    .await?
    .ok_or(AUTH)?;
    password_job(pw, Some(stored.clone())).await?;
    let mut tx = db.begin().await?;
    // Serialize infrequent access changes, including opposing demotions.
    sqlx::query("SELECT pg_advisory_xact_lock(183562,3)")
        .execute(&mut *tx)
        .await?;
    sqlx::query_scalar::<_, Uuid>(
        "SELECT a.id FROM jkc_identity.accounts a JOIN jkc_identity.sessions s ON s.account_id=a.id
 WHERE a.id=$1 AND a.password_hash=$2 AND a.state='active' AND s.digest=$3
 AND s.expires_at>clock_timestamp() AND (NOT $4 OR a.role='admin') FOR UPDATE OF a,s",
    )
    .bind(u.id)
    .bind(stored)
    .bind(bearer(h)?)
    .bind(admin)
    .fetch_optional(&mut *tx)
    .await?
    .ok_or(AUTH)?;
    Ok((tx, u.id))
}
#[derive(sqlx::FromRow)]
struct Access {
    role: String,
    state: String,
    has_password: bool,
}
async fn lock(tx: &mut Tx<'_>, id: Uuid) -> Result<Access, Failure> {
    sqlx::query_as("SELECT role,state,password_hash IS NOT NULL AS has_password FROM jkc_identity.accounts a WHERE id=$1
 AND NOT EXISTS(SELECT 1 FROM jkc_identity.account_closures WHERE account_id=a.id) FOR UPDATE")
 .bind(id).fetch_optional(&mut **tx).await?.ok_or(Failure(StatusCode::NOT_FOUND))
}
async fn record(
    mut tx: Tx<'_>,
    actor: Option<Uuid>,
    target: Uuid,
    action: &str,
    old: Access,
    role: &str,
    state: &str,
) -> Result<(), Failure> {
    let count = sqlx::query("DELETE FROM jkc_identity.sessions WHERE account_id=$1")
        .bind(target)
        .execute(&mut *tx)
        .await?
        .rows_affected();
    sqlx::query("DELETE FROM jkc_identity.recovery WHERE account_id=$1")
        .bind(target)
        .execute(&mut *tx)
        .await?;
    sqlx::query("INSERT INTO jkc_identity.audit(event_id,actor_id,target_id,action,previous_role,previous_state,resulting_role,resulting_state,revoked_sessions)
 VALUES($1,$2,$3,$4,$5,$6,$7,$8,$9)").bind(Uuid::new_v4()).bind(actor).bind(target).bind(action)
 .bind(old.role).bind(old.state).bind(role).bind(state).bind(count as i64).execute(&mut *tx).await?;
    tx.commit().await?;
    Ok(())
}

pub(super) async fn manage(
    State(app): State<App>,
    h: HeaderMap,
    Path(raw): Path<String>,
    body: Body<Manage>,
) -> Reply {
    let db = app.db()?;
    require_admin(db, &h).await?;
    let target = Uuid::parse_str(&raw).map_err(|_| BAD)?;
    let req = input(body)?;
    let (mut tx, actor) = validate(db, &h, req.current_password, true).await?;
    if actor == target && !matches!(req.action, Action::Revoke) {
        return Err(FORBIDDEN);
    }
    let old = lock(&mut tx, target).await?;
    let mut role = old.role.clone();
    let mut state = old.state.clone();
    let action = match req.action {
        Action::Ban => {
            state = "banned".into();
            "ban"
        }
        Action::Unban if state == "banned" => {
            state = if old.has_password {
                "active"
            } else {
                "pending"
            }
            .into();
            "unban"
        }
        Action::Promote if state == "active" => {
            role = "admin".into();
            "promote"
        }
        Action::Demote => {
            role = "user".into();
            "demote"
        }
        Action::Revoke => "revoke",
        _ => return Err(CONFLICT),
    };
    if action != "revoke" {
        sqlx::query("UPDATE jkc_identity.accounts SET role=$2,state=$3 WHERE id=$1")
            .bind(target)
            .bind(&role)
            .bind(&state)
            .execute(&mut *tx)
            .await?;
    }
    record(tx, Some(actor), target, action, old, &role, &state).await?;
    ok(json!({"id":target,"role":role,"state":state,"revoked":true}))
}
pub(super) async fn close(State(app): State<App>, h: HeaderMap, body: Body<Closure>) -> Reply {
    let db = app.db()?;
    authenticate(db, &h).await?;
    let req = input(body)?;
    if !req.confirm {
        return Err(BAD);
    }
    let (mut tx, id) = validate(db, &h, req.current_password, false).await?;
    let old = lock(&mut tx, id).await?;
    if old.role == "admin" {
        return Err(CONFLICT);
    }
    sqlx::query("INSERT INTO jkc_identity.account_closures(account_id,avatar_id) SELECT id,avatar_id FROM jkc_identity.accounts WHERE id=$1")
 .bind(id).execute(&mut *tx).await?;
    sqlx::query("UPDATE jkc_identity.accounts SET state='banned',password_hash=NULL,nickname='',avatar_id=NULL WHERE id=$1").bind(id).execute(&mut *tx).await?;
    record(tx, Some(id), id, "close", old, "user", "closed").await?;
    ok(json!({"closed":true,"cleanup_pending":true}))
}

/// Offline, trusted provisioning only. Requires separate database privileges.
pub async fn set_access(db: &PgPool, id: Uuid, admin: bool, banned: bool) -> Result<(), Failure> {
    let mut tx = db.begin().await?;
    sqlx::query("SELECT pg_advisory_xact_lock(183562,3)")
        .execute(&mut *tx)
        .await?;
    let old = lock(&mut tx, id).await?;
    let role = if admin { "admin" } else { "user" };
    let state = if banned {
        "banned"
    } else if old.has_password {
        "active"
    } else {
        "pending"
    };
    if admin && !old.has_password {
        return Err(CONFLICT);
    }
    sqlx::query("UPDATE jkc_identity.accounts SET role=$2,state=$3 WHERE id=$1")
        .bind(id)
        .bind(role)
        .bind(state)
        .execute(&mut *tx)
        .await?;
    record(tx, None, id, "provision", old, role, state).await
}
