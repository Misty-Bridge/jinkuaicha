//! Self-hosted identity. Administrative migration and verification have no HTTP routes.
use argon2::{password_hash::SaltString, Argon2, PasswordHash, PasswordHasher, PasswordVerifier};
use axum::{
    extract::{rejection::JsonRejection, DefaultBodyLimit, Path, State},
    http::{HeaderMap, StatusCode},
    response::{IntoResponse, Response},
    routing::{delete, get, post},
    Json, Router,
};
use chrono::{DateTime, Utc};
use rand::{rngs::OsRng, RngCore};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use sqlx::PgPool;
use uuid::Uuid;

pub mod cloud;
mod management;
pub mod migration;
mod profile;
pub use management::set_access;
pub use profile::*;
use std::sync::Arc;

#[derive(Clone)]
struct App {
    pool: Option<PgPool>,
    registration: Registration,
    queue_enabled: bool,
    avatars: Option<Arc<dyn PrivateAvatars>>,
}
impl App {
    fn db(&self) -> Result<&PgPool, Failure> {
        self.pool.as_ref().ok_or(OFFLINE)
    }
}

pub fn router(pool: Option<PgPool>) -> Router {
    let mode = match std::env::var("JKC_ALLOW_REGISTRATION").as_deref() {
        Ok("1") => Registration::Verify,
        #[cfg(debug_assertions)]
        Ok("local-test") => Registration::Synthetic,
        _ => Registration::Closed,
    };
    let avatars = if std::env::var("JKC_PRIVATE_AVATARS").as_deref() == Ok("local-sdk") {
        cloud::LocalSdk::connect()
            .ok()
            .map(|c| Arc::new(c) as Arc<dyn PrivateAvatars>)
    } else {
        None
    };
    assemble(
        pool,
        mode,
        avatars,
        std::env::var("JKC_MAIL_QUEUE").as_deref() == Ok("enabled"),
    )
}
#[derive(Clone, Copy, PartialEq)]
pub enum Registration {
    Closed,
    Verify,
    #[cfg(debug_assertions)]
    Synthetic,
}
pub fn configured_router(
    pool: Option<PgPool>,
    registration: Registration,
    avatars: Option<Arc<dyn PrivateAvatars>>,
) -> Router {
    assemble(pool, registration, avatars, true)
}
fn assemble(
    pool: Option<PgPool>,
    registration: Registration,
    avatars: Option<Arc<dyn PrivateAvatars>>,
    queue_enabled: bool,
) -> Router {
    Router::new()
        .route("/api/v1/auth/register", post(register))
        .route("/api/v1/admin/users", get(management::users))
        .route("/api/v1/admin/users/{id}", post(management::manage))
        .route("/api/v1/auth/close", post(management::close))
        .route("/api/v1/auth/login", post(login))
        .route(
            "/api/v1/auth/me",
            get(me).put(profile::edit).patch(profile::edit),
        )
        .route(
            "/api/v1/auth/avatar",
            get(profile::avatar).put(profile::upload),
        )
        .route("/api/v1/auth/verify", post(verify))
        .route("/api/v1/auth/password", post(change_password))
        .route("/api/v1/auth/logout", post(logout))
        .route("/api/v1/auth/recover", post(recover))
        .route("/api/v1/auth/reset", post(reset))
        .route("/api/v1/watchlist", get(list).post(add))
        .route("/api/v1/watchlist/{code}", delete(remove))
        .route("/api/v1/settings", get(settings).put(save))
        .layer(DefaultBodyLimit::max(32768))
        .layer(axum::middleware::map_response(
            |mut res: Response| async move {
                res.headers_mut().insert(
                    "cache-control",
                    axum::http::HeaderValue::from_static("no-store"),
                );
                res
            },
        ))
        .with_state(App {
            pool,
            registration,
            queue_enabled,
            avatars,
        })
}
#[derive(Debug)]
pub struct Failure(StatusCode);
const BAD: Failure = Failure(StatusCode::BAD_REQUEST);
const AUTH: Failure = Failure(StatusCode::UNAUTHORIZED);
const OFFLINE: Failure = Failure(StatusCode::SERVICE_UNAVAILABLE);
impl From<sqlx::Error> for Failure {
    fn from(_: sqlx::Error) -> Self {
        OFFLINE
    }
}
impl IntoResponse for Failure {
    fn into_response(self) -> Response {
        let s = self.0;
        (s,Json(json!({"code":s.as_u16(),"message":s.canonical_reason().unwrap_or("error").to_ascii_lowercase()}))).into_response()
    }
}
type Reply = Result<Json<Value>, Failure>;
type Body<T> = Result<Json<T>, JsonRejection>;
fn input<T>(body: Body<T>) -> Result<T, Failure> {
    Ok(body.map_err(|_| BAD)?.0)
}
fn ok(data: Value) -> Reply {
    Ok(Json(json!({"code":0,"message":"success","data":data})))
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Credentials {
    email: String,
    password: String,
}
fn email(raw: &str) -> Result<String, Failure> {
    let s = raw.trim().to_ascii_lowercase();
    if !s.is_ascii()
        || s.len() > 254
        || !email_address::EmailAddress::is_valid(&s)
        || s.contains(['<', '>', ' ', '\r', '\n'])
    {
        return Err(BAD);
    }
    Ok(s)
}
fn digest(token: &str) -> Vec<u8> {
    Sha256::digest(token.as_bytes()).to_vec()
}
fn random_token() -> String {
    let mut bytes = [0u8; 32];
    OsRng.fill_bytes(&mut bytes);
    hex::encode(bytes)
}
fn bearer(h: &HeaderMap) -> Result<Vec<u8>, Failure> {
    let t = h
        .get("authorization")
        .and_then(|x| x.to_str().ok())
        .and_then(|x| x.strip_prefix("Bearer "))
        .ok_or(AUTH)?;
    if t.len() != 64
        || !t.bytes().all(|x| x.is_ascii_hexdigit())
        || h.get_all("authorization").iter().count() != 1
    {
        return Err(AUTH);
    }
    Ok(digest(t))
}
// Cap memory used by concurrent Argon2 jobs. Keep the permit through cancellation.
async fn password_job(password: String, existing: Option<String>) -> Result<String, Failure> {
    static SLOTS: tokio::sync::Semaphore = tokio::sync::Semaphore::const_new(4);
    if password.is_empty()
        || password.chars().count() > 128
        || (existing.is_none() && password.chars().count() < 12)
    {
        return Err(BAD);
    }
    // Bound both resident memory and CPU bursts. A blocking verification keeps
    // its permits until completion, even if the HTTP future is cancelled.
    let weight = match existing.as_deref() {
        Some(hash) if hash.starts_with("$2") => {
            match hash
                .parse::<bcrypt::HashParts>()
                .map_err(|_| AUTH)?
                .get_cost()
            {
                4..=10 => 1,
                11..=12 => 2,
                13..=14 => 4,
                _ => return Err(AUTH),
            }
        }
        _ => 1,
    };
    let permit = SLOTS
        .try_acquire_many(weight)
        .map_err(|_| Failure(StatusCode::TOO_MANY_REQUESTS))?;
    tokio::task::spawn_blocking(move || {
        let _permit = permit;
        let algo = Argon2::default();
        if let Some(hash) = existing {
            if hash.starts_with("$2") {
                if password.len() > 72
                    || !bcrypt::verify(password.as_bytes(), &hash).unwrap_or(false)
                {
                    return Err(AUTH);
                }
                return algo
                    .hash_password(password.as_bytes(), &SaltString::generate(&mut OsRng))
                    .map(|h| h.to_string())
                    .map_err(|_| OFFLINE);
            }
            algo.verify_password(
                password.as_bytes(),
                &PasswordHash::new(&hash).map_err(|_| AUTH)?,
            )
            .map_err(|_| AUTH)?;
            Ok(hash)
        } else {
            algo.hash_password(password.as_bytes(), &SaltString::generate(&mut OsRng))
                .map(|h| h.to_string())
                .map_err(|_| OFFLINE)
        }
    })
    .await
    .map_err(|_| OFFLINE)?
}
#[derive(Serialize, sqlx::FromRow)]
struct User {
    id: Uuid,
    email: String,
    nickname: String,
    role: String,
    has_avatar: bool,
}
async fn current(db: &PgPool, h: &HeaderMap) -> Result<User, Failure> {
    sqlx::query_as("SELECT a.id,a.email,a.nickname,a.role,a.avatar_id IS NOT NULL AS has_avatar FROM jkc_identity.accounts a JOIN jkc_identity.sessions s ON a.id=s.account_id WHERE s.digest=$1 AND s.expires_at>now() AND a.state='active'")
 .bind(bearer(h)?).fetch_optional(db).await?.ok_or(AUTH)
}
async fn register(State(app): State<App>, body: Body<Credentials>) -> Reply {
    let db = app.db()?;
    if app.registration == Registration::Closed {
        return Err(Failure(StatusCode::FORBIDDEN));
    }
    let c = input(body)?;
    let address = email(&c.email)?;
    if app.registration == Registration::Verify {
        if !app.queue_enabled {
            return Err(OFFLINE);
        }
        if !(12..=128).contains(&c.password.chars().count()) {
            return Err(BAD);
        }
        sqlx::query("INSERT INTO jkc_identity.enrollment(email) SELECT $1::text WHERE NOT EXISTS(SELECT 1 FROM jkc_identity.accounts WHERE email=$1) ON CONFLICT(email) DO UPDATE SET requested_at=now(),digest=NULL,expires_at=NULL,attempts=0,next_attempt=now()
 WHERE jkc_identity.enrollment.requested_at<now()-interval '30 minutes' OR
 (jkc_identity.enrollment.expires_at IS NOT NULL AND jkc_identity.enrollment.expires_at<now() AND jkc_identity.enrollment.requested_at<now()-interval '1 minute')").bind(address).execute(db).await?;
        return ok(
            json!({"accepted":true,"verification_required":true,"delivery":"queued_or_ignored"}),
        );
    }
    let hash = password_job(c.password, None).await?;
    let mut tx = db.begin().await?;
    let user:User=sqlx::query_as("INSERT INTO jkc_identity.accounts(id,email,password_hash,state) VALUES($1,$2,$3,'active') ON CONFLICT DO NOTHING RETURNING id,email,nickname,role,avatar_id IS NOT NULL AS has_avatar")
 .bind(Uuid::new_v4()).bind(address).bind(hash).fetch_optional(&mut *tx).await?.ok_or(Failure(StatusCode::CONFLICT))?;
    issue(tx, user).await
}
async fn login(State(app): State<App>, body: Body<Credentials>) -> Reply {
    let db = app.db()?;
    let c = input(body)?;
    let address = email(&c.email)?;
    let stored: Option<String> = sqlx::query_scalar(
        "SELECT password_hash FROM jkc_identity.accounts WHERE email=$1 AND state='active'",
    )
    .bind(&address)
    .fetch_optional(db)
    .await?;
    let known = stored.is_some();
    if !known && c.password.chars().count() < 12 {
        return Err(AUTH);
    }
    let checked = password_job(c.password, stored.clone()).await?;
    if !known {
        return Err(AUTH);
    }
    // Re-check under lock so a concurrent reset cannot leave an old login valid.
    let mut tx = db.begin().await?;
    let user=sqlx::query_as("UPDATE jkc_identity.accounts SET password_hash=$3,last_login=now() WHERE email=$1 AND state='active' AND password_hash=$2 RETURNING id,email,nickname,role,avatar_id IS NOT NULL AS has_avatar").bind(address).bind(stored).bind(checked).fetch_optional(&mut *tx).await?.ok_or(AUTH)?;
    issue(tx, user).await
}
async fn issue(mut tx: sqlx::Transaction<'_, sqlx::Postgres>, user: User) -> Reply {
    let token = random_token();
    let expires:DateTime<Utc>=sqlx::query_scalar("INSERT INTO jkc_identity.sessions(digest,account_id,expires_at) VALUES($1,$2,now()+interval '24 hours') RETURNING expires_at").bind(digest(&token)).bind(user.id).fetch_one(&mut *tx).await?;
    tx.commit().await?;
    ok(json!({"user":user,"token":token,"expires_at":expires}))
}
async fn me(State(app): State<App>, h: HeaderMap) -> Reply {
    ok(json!(current(app.db()?, &h).await?))
}
async fn logout(State(app): State<App>, h: HeaderMap) -> Reply {
    let db = app.db()?;
    let user = current(db, &h).await?;
    sqlx::query("DELETE FROM jkc_identity.sessions WHERE account_id=$1 AND digest=$2")
        .bind(user.id)
        .bind(bearer(&h)?)
        .execute(db)
        .await?;
    ok(json!({"logged_out":true}))
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Recovery {
    email: String,
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Reset {
    token: String,
    password: String,
}

async fn recover(State(app): State<App>, body: Body<Recovery>) -> Reply {
    let db = app.db()?;
    if !app.queue_enabled {
        return Err(OFFLINE);
    }
    let address = email(&input(body)?.email)?;
    sqlx::query("INSERT INTO jkc_identity.recovery(account_id) SELECT id FROM jkc_identity.accounts WHERE email=$1 AND state='active' ON CONFLICT(account_id) DO UPDATE SET requested_at=now(),digest=NULL,expires_at=NULL,attempts=0,next_attempt=now()
 WHERE jkc_identity.recovery.requested_at<now()-interval '30 minutes' OR
 (jkc_identity.recovery.expires_at IS NOT NULL AND jkc_identity.recovery.expires_at<now() AND jkc_identity.recovery.requested_at<now()-interval '1 minute')").bind(address).execute(db).await?;
    ok(json!({"accepted":true,"delivery":"queued_or_ignored"}))
}
/// Trusted verifier only. Never expose through an HTTP handler or log the result.
pub async fn verified_recovery(db: &PgPool, id: Uuid) -> Result<String, Failure> {
    let t = random_token();
    sqlx::query_scalar::<_,Uuid>("UPDATE jkc_identity.recovery r SET digest=$1,expires_at=now()+interval '15 minutes', attempts=r.attempts+1,next_attempt=now()+interval '1 minute'*(r.attempts+1) FROM jkc_identity.accounts a WHERE r.account_id=a.id AND a.id=$2 AND a.state='active' AND requested_at>now()-interval '30 minutes' AND r.digest IS NULL AND r.attempts<3 AND r.next_attempt<=now() RETURNING r.account_id")
 .bind(digest(&t)).bind(id).fetch_optional(db).await?.ok_or(AUTH)?;
    Ok(t)
}
async fn reset(State(app): State<App>, body: Body<Reset>) -> Reply {
    let db = app.db()?;
    let req = input(body)?;
    let key = digest(&req.token);
    let id: Uuid = sqlx::query_scalar(
        "SELECT account_id FROM jkc_identity.recovery WHERE digest=$1 AND expires_at>now()",
    )
    .bind(&key)
    .fetch_optional(db)
    .await?
    .ok_or(AUTH)?;
    let hash = password_job(req.password, None).await?;
    let mut tx = db.begin().await?;
    // Active accounts need no permission to change state. Any pending
    // activation also requires an independent verifier and explicit DB rights.
    let changed = sqlx::query(
        "UPDATE jkc_identity.accounts SET password_hash=$1 WHERE id=$2 AND state='active'",
    )
    .bind(&hash)
    .bind(id)
    .execute(&mut *tx)
    .await?
    .rows_affected();
    if changed == 0 {
        sqlx::query_scalar::<_,Uuid>("UPDATE jkc_identity.accounts SET password_hash=$1,state='active' WHERE id=$2 AND state='pending' RETURNING id")
          .bind(hash).bind(id).fetch_optional(&mut *tx).await?.ok_or(AUTH)?;
    }
    sqlx::query_scalar::<_,Uuid>("DELETE FROM jkc_identity.recovery WHERE account_id=$1 AND digest=$2 AND expires_at>clock_timestamp() RETURNING account_id").bind(id).bind(key).fetch_optional(&mut *tx).await?.ok_or(AUTH)?;
    sqlx::query("DELETE FROM jkc_identity.sessions WHERE account_id=$1")
        .bind(id)
        .execute(&mut *tx)
        .await?;
    tx.commit().await?;
    ok(json!({"reset":true}))
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Fund {
    fund_code: String,
}
fn code_ok(s: &str) -> bool {
    s.len() == 6 && s.bytes().all(|b| b.is_ascii_digit())
}
async fn list(State(app): State<App>, h: HeaderMap) -> Reply {
    let db = app.db()?;
    let u = current(db, &h).await?;
    let codes:Vec<String>=sqlx::query_scalar("SELECT fund_code FROM jkc_identity.watchlist WHERE account_id=$1 ORDER BY added_at,fund_code").bind(u.id).fetch_all(db).await?;
    ok(Value::Array(
        codes.into_iter().map(|c| json!({"fund_code":c})).collect(),
    ))
}
async fn add(State(app): State<App>, h: HeaderMap, body: Body<Fund>) -> Reply {
    let db = app.db()?;
    let u = current(db, &h).await?;
    let c = input(body)?.fund_code;
    if !code_ok(&c) {
        return Err(BAD);
    }
    let inserted=sqlx::query("INSERT INTO jkc_identity.watchlist(account_id,fund_code) VALUES($1,$2) ON CONFLICT DO NOTHING").bind(u.id).bind(&c).execute(db).await?.rows_affected()>0;
    ok(json!({"fund_code":c,"added":inserted}))
}
async fn remove(State(app): State<App>, h: HeaderMap, Path(c): Path<String>) -> Reply {
    let db = app.db()?;
    let u = current(db, &h).await?;
    if !code_ok(&c) {
        return Err(BAD);
    }
    let deleted =
        sqlx::query("DELETE FROM jkc_identity.watchlist WHERE account_id=$1 AND fund_code=$2")
            .bind(u.id)
            .bind(c)
            .execute(db)
            .await?
            .rows_affected()
            > 0;
    ok(json!({"deleted":deleted}))
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Settings {
    pub dark_mode: String,
    pub default_page: String,
    pub page_size: u16,
    pub show_suspended: bool,
    pub columns_config: Value,
}
impl Settings {
    fn validate(&self) -> Result<(), Failure> {
        if !(10..=100).contains(&self.page_size)
            || !matches!(self.dark_mode.as_str(), "dark" | "light" | "auto")
            || self.default_page.is_empty()
            || self.default_page.len() > 64
            || !self
                .default_page
                .bytes()
                .all(|c| c.is_ascii_alphanumeric() || b"-_".contains(&c))
            || !matches!(
                self.columns_config,
                Value::Null | Value::Object(_) | Value::Array(_)
            )
        {
            return Err(BAD);
        }
        Ok(())
    }
}
async fn settings(State(app): State<App>, h: HeaderMap) -> Reply {
    let db = app.db()?;
    let u = current(db, &h).await?;
    let prefs: Option<Value> =
        sqlx::query_scalar("SELECT prefs FROM jkc_identity.settings WHERE account_id=$1")
            .bind(u.id)
            .fetch_optional(db)
            .await?;
    ok(prefs.unwrap_or_else(||json!({"dark_mode":"light","default_page":"lof","page_size":20,"show_suspended":false,"columns_config":null})))
}
async fn save(State(app): State<App>, h: HeaderMap, body: Body<Settings>) -> Reply {
    let db = app.db()?;
    let u = current(db, &h).await?;
    let s = input(body)?;
    s.validate()?;
    let prefs = json!(s);
    sqlx::query("INSERT INTO jkc_identity.settings(account_id,prefs) VALUES($1,$2) ON CONFLICT(account_id) DO UPDATE SET prefs=excluded.prefs").bind(u.id).bind(&prefs).execute(db).await?;
    ok(prefs)
}

/// Inject a private delivery adapter only after the sender is configured.
/// Neither the router nor the HTTP client receives an outbound delivery capability.
#[async_trait::async_trait]
pub trait VerificationMail: Send + Sync {
    async fn send(&self, to: &str, kind: Purpose, token: &str) -> Result<(), DeliveryError>;
}
#[derive(Clone, Copy, PartialEq)]
pub enum Purpose {
    Enrollment,
    Recovery,
}
#[derive(Debug)]
pub struct DeliveryError;

pub async fn deliver_enrollment(
    db: &PgPool,
    address: &str,
    mail: &dyn VerificationMail,
) -> Result<(), Failure> {
    let address = email(address)?;
    let t = random_token();
    sqlx::query_scalar::<_,String>("UPDATE jkc_identity.enrollment SET digest=$1,expires_at=now()+interval '15 minutes', attempts=attempts+1,next_attempt=now()+interval '1 minute'*(attempts+1) WHERE email=$2 AND requested_at>now()-interval '30 minutes' AND digest IS NULL AND attempts<3 AND next_attempt<=now() RETURNING email")
 .bind(digest(&t)).bind(&address).fetch_optional(db).await?.ok_or(BAD)?;
    if mail.send(&address, Purpose::Enrollment, &t).await.is_err() {
        sqlx::query(
            "UPDATE jkc_identity.enrollment SET digest=NULL,expires_at=NULL WHERE digest=$1",
        )
        .bind(digest(&t))
        .execute(db)
        .await?;
        return Err(OFFLINE);
    }
    Ok(())
}
/// Pending accounts require independent proof and cannot use this automatic delivery path.
pub async fn deliver_recovery(
    db: &PgPool,
    id: Uuid,
    mail: &dyn VerificationMail,
) -> Result<(), Failure> {
    let address: String = sqlx::query_scalar(
        "SELECT email FROM jkc_identity.accounts WHERE id=$1 AND state='active'",
    )
    .bind(id)
    .fetch_optional(db)
    .await?
    .ok_or(AUTH)?;
    let t = verified_recovery(db, id).await?;
    if mail.send(&address, Purpose::Recovery, &t).await.is_err() {
        sqlx::query("UPDATE jkc_identity.recovery SET digest=NULL,expires_at=NULL WHERE digest=$1")
            .bind(digest(&t))
            .execute(db)
            .await?;
        return Err(OFFLINE);
    }
    Ok(())
}
async fn verify(State(app): State<App>, body: Body<Reset>) -> Reply {
    let db = app.db()?;
    if app.registration != Registration::Verify {
        return Err(Failure(StatusCode::FORBIDDEN));
    }
    let req = input(body)?;
    let key = digest(&req.token);
    let mut tx = db.begin().await?;
    let address: String = sqlx::query_scalar(
        "DELETE FROM jkc_identity.enrollment WHERE digest=$1 AND expires_at>now() RETURNING email",
    )
    .bind(key)
    .fetch_optional(&mut *tx)
    .await?
    .ok_or(AUTH)?;
    let hash = password_job(req.password, None).await?;
    sqlx::query_scalar::<_,Uuid>("INSERT INTO jkc_identity.accounts(id,email,password_hash,state) VALUES($1,$2,$3,'active') ON CONFLICT DO NOTHING RETURNING id")
 .bind(Uuid::new_v4()).bind(address).bind(hash).fetch_optional(&mut *tx).await?.ok_or(Failure(StatusCode::CONFLICT))?;
    tx.commit().await?;
    ok(json!({"verified":true}))
}
#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct ChangePassword {
    current_password: String,
    password: String,
}

async fn change_password(
    State(app): State<App>,
    h: HeaderMap,
    body: Body<ChangePassword>,
) -> Reply {
    let db = app.db()?;
    let user = current(db, &h).await?;
    let c = input(body)?;
    let stored: String = sqlx::query_scalar(
        "SELECT password_hash FROM jkc_identity.accounts WHERE id=$1 AND state='active'",
    )
    .bind(user.id)
    .fetch_optional(db)
    .await?
    .ok_or(AUTH)?;
    password_job(c.current_password, Some(stored.clone())).await?;
    let updated = password_job(c.password, None).await?;
    let mut tx = db.begin().await?;
    sqlx::query_scalar::<_,Uuid>("UPDATE jkc_identity.accounts SET password_hash=$1 WHERE id=$2 AND state='active' AND password_hash=$3 AND EXISTS(SELECT 1 FROM jkc_identity.sessions WHERE account_id=$2 AND digest=$4 AND expires_at>clock_timestamp()) RETURNING id")
 .bind(updated).bind(user.id).bind(stored).bind(bearer(&h)?).fetch_optional(&mut *tx).await?.ok_or(AUTH)?;
    sqlx::query("DELETE FROM jkc_identity.sessions WHERE account_id=$1")
        .bind(user.id)
        .execute(&mut *tx)
        .await?;
    sqlx::query("DELETE FROM jkc_identity.recovery WHERE account_id=$1")
        .bind(user.id)
        .execute(&mut *tx)
        .await?;
    tx.commit().await?;
    ok(json!({"changed":true}))
}
/// Request-scoped identity. Resolve afresh on every protected operation.
pub struct Principal {
    pub id: Uuid,
    pub role: String,
}
impl Principal {
    pub fn is_admin(&self) -> bool {
        self.role == "admin"
    }
}
impl Failure {
    pub fn status(&self) -> StatusCode {
        self.0
    }
}
pub async fn authenticate(pool: &PgPool, headers: &HeaderMap) -> Result<Principal, Failure> {
    let (id,role):(Uuid,String)=sqlx::query_as(
 "SELECT a.id,a.role FROM jkc_identity.accounts a JOIN jkc_identity.sessions s ON a.id=s.account_id
  WHERE s.digest=$1 AND s.expires_at>clock_timestamp() AND a.state='active'")
 .bind(bearer(headers)?).fetch_optional(pool).await?.ok_or(AUTH)?;
    Ok(Principal { id, role })
}
pub async fn require_admin(pool: &PgPool, headers: &HeaderMap) -> Result<Principal, Failure> {
    let caller = authenticate(pool, headers).await?;
    if !caller.is_admin() {
        return Err(Failure(StatusCode::FORBIDDEN));
    }
    Ok(caller)
}
