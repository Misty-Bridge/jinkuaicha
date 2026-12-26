use axum::{
    body::{to_bytes, Body},
    http::Request,
    Router,
};
use jkc_identity::*;
use serde_json::{json, Value};
use sqlx::PgPool;
use std::sync::Mutex;
use tower::ServiceExt;
use uuid::Uuid;

async fn api(
    app: &Router,
    method: &str,
    path: &str,
    token: &str,
    body: Value,
    expected: u16,
) -> Value {
    let mut req = Request::builder()
        .method(method)
        .uri(format!("/api/v1/{path}"))
        .header("content-type", "application/json");
    if !token.is_empty() {
        req = req.header("authorization", format!("Bearer {token}"))
    }
    let res = app
        .clone()
        .oneshot(req.body(Body::from(body.to_string())).unwrap())
        .await
        .unwrap();
    assert_eq!(res.status(), expected, "{path}");
    assert_eq!(res.headers()["cache-control"], "no-store");
    let v: Value =
        serde_json::from_slice(&to_bytes(res.into_body(), 65536).await.unwrap()).unwrap();
    assert_eq!(v["code"], if expected == 200 { 0 } else { expected });
    v["data"].clone()
}
#[tokio::test]
async fn no_database() {
    for (method, path) in [
        ("GET", "auth/me"),
        ("GET", "watchlist"),
        ("POST", "auth/register"),
        ("POST", "auth/login"),
        ("POST", "auth/recover"),
        ("POST", "auth/reset"),
        ("POST", "auth/logout"),
        ("GET", "settings"),
    ] {
        api(&router(None), method, path, "", Value::Null, 503).await;
    }
}

#[derive(Default)]
struct Sink(Mutex<Option<String>>);
#[async_trait::async_trait]
impl VerificationMail for Sink {
    async fn send(&self, _: &str, _: Purpose, t: &str) -> Result<(), DeliveryError> {
        self.0.lock().unwrap().replace(t.into());
        Ok(())
    }
}
impl Sink {
    fn take(&self) -> String {
        self.0.lock().unwrap().take().unwrap()
    }
}
fn random() -> String {
    Uuid::new_v4().to_string()
}
fn addr() -> String {
    format!("{}@example.invalid", random())
}
fn token(v: &Value) -> &str {
    v["token"].as_str().unwrap()
}

async fn db() -> PgPool {
    let pool = PgPool::connect("postgresql://postgres@127.0.0.1:55433/jkc_identity_test")
        .await
        .expect("local synthetic database");
    initialize(&pool).await;
    pool
}
async fn initialize(pool: &PgPool) {
    for statement in [
        include_str!("../migrations/0001_identity.sql"),
        include_str!("../migrations/0002_management.sql"),
        include_str!("../migrations/0003_sync_mail.sql"),
    ] {
        sqlx::raw_sql(statement).execute(pool).await.unwrap();
    }
}

#[tokio::test]
#[ignore = "dedicated loopback database; run serially"]
async fn fresh_database() {
    let db = db().await;
    let mail = Sink::default();
    let app = configured_router(Some(db.clone()), Registration::Verify, None);
    let address = addr();
    let c = json!({"email":address,"password":random()});
    let closed = configured_router(Some(db.clone()), Registration::Closed, None);
    api(&closed, "POST", "auth/register", "", c.clone(), 403).await;
    let accepted = api(&app, "POST", "auth/register", "", c.clone(), 200).await;
    assert!(accepted["verification_required"] == true && accepted.get("token").is_none());
    api(&app, "POST", "auth/login", "", c.clone(), 401).await;
    deliver_enrollment(&db, &address, &mail).await.unwrap();
    let req = json!({"token":mail.take(),"password":c["password"]});
    api(&app, "POST", "auth/verify", "", req.clone(), 200).await;
    api(&app, "POST", "auth/verify", "", req, 401).await;
    let login = api(&app, "POST", "auth/login", "", c.clone(), 200).await;
    let t = token(&login);
    let id: Uuid = serde_json::from_value(login["user"]["id"].clone()).unwrap();
    api(&app, "GET", "auth/me", "", Value::Null, 401).await;
    api(&app, "GET", "auth/me", &random(), Value::Null, 401).await;
    api(
        &app,
        "PATCH",
        "auth/me",
        t,
        json!({"role":"admin","nickname":"x"}),
        400,
    )
    .await;
    let me = api(&app, "PATCH", "auth/me", t, json!({"nickname":"合成"}), 200).await;
    assert!(me["nickname"] == "合成" && me["role"] == "user");
    api(&app, "GET", "auth/avatar", t, Value::Null, 503).await;
    api(
        &app,
        "POST",
        "watchlist",
        t,
        json!({"fund_code":"000001","user_id":id}),
        400,
    )
    .await;
    api(
        &app,
        "POST",
        "watchlist",
        t,
        json!({"fund_code":"000001"}),
        200,
    )
    .await;
    let prefs = json!({"dark_mode":"dark","default_page":"lof","page_size":50,"show_suspended":true,"columns_config":null});
    api(&app, "PUT", "settings", t, prefs.clone(), 200).await;
    assert_eq!(
        api(&app, "GET", "settings", t, Value::Null, 200).await,
        prefs
    );
    let b = addr();
    let cred = json!({"email":b,"password":random()});
    api(&app, "POST", "auth/register", "", cred.clone(), 200).await;
    deliver_enrollment(&db, &b, &mail).await.unwrap();
    api(
        &app,
        "POST",
        "auth/verify",
        "",
        json!({"token":mail.take(),"password":cred["password"]}),
        200,
    )
    .await;
    let second = api(&app, "POST", "auth/login", "", cred.clone(), 200).await;
    let other = token(&second);
    assert_eq!(
        api(&app, "GET", "watchlist", other, Value::Null, 200).await,
        json!([])
    );
    assert_eq!(
        api(&app, "DELETE", "watchlist/000001", other, Value::Null, 200).await["deleted"],
        false
    );
    assert_eq!(
        api(&app, "GET", "settings", other, Value::Null, 200).await["dark_mode"],
        "light"
    );
    assert_eq!(
        api(&app, "GET", "watchlist", t, Value::Null, 200).await,
        json!([{"fund_code":"000001"}])
    );
    api(&app, "POST", "auth/logout", other, Value::Null, 200).await;
    api(&app, "GET", "auth/me", other, Value::Null, 401).await;
    let again = api(&app, "POST", "auth/login", "", cred, 200).await;
    sqlx::query("UPDATE jkc_identity.sessions SET expires_at=now() WHERE account_id=$1")
        .bind(serde_json::from_value::<Uuid>(again["user"]["id"].clone()).unwrap())
        .execute(&db)
        .await
        .unwrap();
    api(&app, "GET", "auth/me", token(&again), Value::Null, 401).await;
    api(
        &app,
        "POST",
        "auth/recover",
        "",
        json!({"email":addr()}),
        200,
    )
    .await;
    api(
        &app,
        "POST",
        "auth/recover",
        "",
        json!({"email":address}),
        200,
    )
    .await;
    deliver_recovery(&db, id, &mail).await.unwrap();
    let pw = random();
    let reset = json!({"token":mail.take(),"password":pw});
    api(&app, "POST", "auth/reset", "", reset.clone(), 200).await;
    api(&app, "POST", "auth/reset", "", reset, 401).await;
    api(&app, "GET", "auth/me", t, Value::Null, 401).await;
    api(&app, "POST", "auth/login", "", c, 401).await;
    let new = json!({"email":address,"password":pw});
    let active = api(&app, "POST", "auth/login", "", new.clone(), 200).await;
    set_access(&db, id, false, true).await.unwrap();
    api(&app, "GET", "auth/me", token(&active), Value::Null, 401).await;
    api(&app, "POST", "auth/login", "", new.clone(), 401).await;
    set_access(&db, id, true, false).await.unwrap();
    api(&app, "GET", "auth/me", token(&active), Value::Null, 401).await;
    assert_eq!(
        api(&app, "POST", "auth/login", "", new, 200).await["user"]["role"],
        "admin"
    );
}
#[tokio::test]
#[ignore = "dedicated loopback database; run serially"]
async fn legacy_database() {
    let db = db().await;
    let id = Uuid::new_v4();
    let email = addr();
    let row = json!({"id":id,"email":email,"nickname":"合成旧账号","role":"admin","status":"active",
 "fund_favorites":[{"fund_code":"000001"},{"fund_code":"000002"}],
 "user_watchlist":[{"fund_code":"000002","sort_order":1},{"fund_code":"000003","sort_order":2}],
 "settings":{"dark_mode":"dark","default_page":"lof","page_size":40,"show_suspended":false,"columns_config":null}});
    let mut user: migration::LegacyUser = serde_json::from_value(row).unwrap();
    migration::stage(&db, &user).await.unwrap();
    assert!(migration::stage(&db, &user).await.is_err());
    let app = configured_router(Some(db.clone()), Registration::Verify, None);
    let mail = Sink::default();
    let credentials = json!({"email":email.to_ascii_uppercase(),"password":random()});
    api(&app, "POST", "auth/register", "", credentials.clone(), 200).await;
    assert!(deliver_enrollment(&db, &email, &mail).await.is_err());
    api(&app, "POST", "auth/login", "", credentials.clone(), 401).await;
    api(
        &app,
        "POST",
        "auth/recover",
        "",
        json!({"email":email}),
        200,
    )
    .await;
    assert!(deliver_recovery(&db, id, &mail).await.is_err());
    assert!(verified_recovery(&db, id).await.is_err());
    sqlx::raw_sql("CREATE ROLE jkc_verifier NOLOGIN NOINHERIT;
    GRANT USAGE ON SCHEMA jkc_identity TO jkc_verifier;
    GRANT SELECT(id,email,role,state,password_hash),UPDATE(last_login) ON jkc_identity.accounts TO jkc_verifier;
    GRANT SELECT(account_id,source,confirmed,source_status,source_revision,snapshot) ON jkc_identity.legacy TO jkc_verifier;
    GRANT SELECT(account_id) ON jkc_identity.account_closures TO jkc_verifier;
    GRANT SELECT,INSERT,UPDATE ON jkc_identity.recovery TO jkc_verifier;
    GRANT SELECT(event_id),INSERT ON jkc_identity.audit TO jkc_verifier;").execute(&db).await.unwrap();
    let case = Uuid::new_v4();
    let old = random() + &random();
    let proof = random() + &random();
    assert_eq!(manual(&db, id, case, &old, 6).await, 0);
    assert_eq!(manual(&db, id, case, &old, 0).await, 1);
    assert_eq!(manual(&db, id, Uuid::new_v4(), &proof, 0).await, 0);
    sqlx::query("UPDATE jkc_identity.recovery SET expires_at=now()-interval '1 second',next_attempt=now()-interval '1 second' WHERE account_id=$1").bind(id).execute(&db).await.unwrap();
    api(
        &app,
        "POST",
        "auth/reset",
        "",
        json!({"token":old,"password":credentials["password"]}),
        401,
    )
    .await;
    assert_eq!(manual(&db, id, case, &proof, 0).await, 0);
    assert_eq!(manual(&db, id, Uuid::new_v4(), &proof, 0).await, 1);
    api(
        &app,
        "POST",
        "auth/reset",
        "",
        json!({"token":old,"password":credentials["password"]}),
        401,
    )
    .await;
    api(
        &app,
        "POST",
        "auth/reset",
        "",
        json!({"token":proof,"password":credentials["password"]}),
        200,
    )
    .await;
    let live = api(&app, "POST", "auth/login", "", credentials, 200).await;
    assert_eq!(live["user"]["id"], json!(id));
    assert_eq!(live["user"]["role"], "user");
    let t = token(&live);
    assert_eq!(
        api(&app, "GET", "watchlist", t, Value::Null, 200)
            .await
            .as_array()
            .unwrap()
            .len(),
        3
    );
    assert_eq!(
        api(&app, "GET", "settings", t, Value::Null, 200).await["page_size"],
        40
    );
    api(&app, "DELETE", "watchlist/000002", t, Value::Null, 200).await;
    let original: Value =
        sqlx::query_scalar("SELECT snapshot FROM jkc_identity.legacy WHERE account_id=$1")
            .bind(id)
            .fetch_one(&db)
            .await
            .unwrap();
    assert!(original == json!(user));
    user.id = Uuid::new_v4();
    user.email = addr();
    user.status = "banned".into();
    user.user_watchlist[0].fund_code = "invalid".into();
    assert!(migration::stage(&db, &user).await.is_err());
    user.user_watchlist[0].fund_code = "000002".into();
    migration::stage(&db, &user).await.unwrap();
    api(
        &app,
        "POST",
        "auth/recover",
        "",
        json!({"email":user.email}),
        200,
    )
    .await;
    assert!(verified_recovery(&db, user.id).await.is_err());
    assert_eq!(manual(&db, user.id, Uuid::new_v4(), &proof, 0).await, 0);
    assert_eq!(manual(&db, id, Uuid::new_v4(), &proof, 0).await, 0);
}
async fn manual(db: &PgPool, id: Uuid, case: Uuid, proof: &str, minutes: i64) -> i64 {
    use sha2::{Digest, Sha256};
    let mut tx = db.begin().await.unwrap();
    sqlx::query("SET LOCAL ROLE jkc_verifier")
        .execute(&mut *tx)
        .await
        .unwrap();
    let count = sqlx::query_scalar(include_str!("../ops/approve-pending.sql"))
        .bind(id)
        .bind(Uuid::new_v4())
        .bind(case)
        .bind(
            chrono::Utc::now() - chrono::Duration::minutes(minutes) - chrono::Duration::seconds(1),
        )
        .bind(Sha256::digest(proof.as_bytes()).to_vec())
        .fetch_one(&mut *tx)
        .await
        .unwrap();
    tx.commit().await.unwrap();
    count
}
async fn empty_database() -> PgPool {
    let admin = PgPool::connect("postgresql://postgres@127.0.0.1:55433/jkc_identity_test")
        .await
        .unwrap();
    let name = format!("synthetic_{}", Uuid::new_v4().simple());
    sqlx::query(&format!("CREATE DATABASE {name}"))
        .execute(&admin)
        .await
        .unwrap();
    PgPool::connect(&format!("postgresql://postgres@127.0.0.1:55433/{name}"))
        .await
        .unwrap()
}
#[tokio::test]
#[ignore = "dedicated loopback database; run serially"]
async fn supabase_transfer() {
    use migration::{transfer, Inventory};
    let src = empty_database().await;
    let dst = empty_database().await;
    sqlx::raw_sql(include_str!("../migrations/0001_identity.sql"))
        .execute(&dst)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../migrations/0003_sync_mail.sql"))
        .execute(&dst)
        .await
        .unwrap();
    sqlx::raw_sql("CREATE SCHEMA auth;
 CREATE TABLE auth.mfa_factors(id uuid);
 CREATE TABLE auth.users(id uuid PRIMARY KEY,email text,encrypted_password text,email_confirmed_at timestamptz,banned_until timestamptz,created_at timestamptz DEFAULT now(),last_sign_in_at timestamptz,deleted_at timestamptz);
 CREATE TABLE public.profiles(id uuid PRIMARY KEY,email text,nickname text,role text,status text,avatar_url text);
 CREATE TABLE public.fund_favorites(user_id uuid,fund_code text,added_at timestamptz DEFAULT now());
 CREATE TABLE public.user_settings(user_id uuid,dark_mode text,default_page text,page_size integer,show_suspended bool,columns_config jsonb);").execute(&src).await.unwrap();
    let ids = [Uuid::new_v4(), Uuid::new_v4(), Uuid::new_v4()];
    let emails = [addr(), addr(), addr()];
    let pw = random()[..9].to_string();
    let hash = bcrypt::hash(&pw, 4).unwrap();
    for i in 0..3 {
        sqlx::query("INSERT INTO auth.users(id,email,encrypted_password,email_confirmed_at) VALUES($1,$2,$3,CASE WHEN $4 THEN now() END)")
 .bind(ids[i]).bind(&emails[i]).bind(&hash).bind(i!=1).execute(&src).await.unwrap();
        sqlx::query("INSERT INTO public.profiles(id,email,nickname,role,status) VALUES($1,$2,'synthetic','admin',$3)")
 .bind(ids[i]).bind(&emails[i]).bind(if i==2{"banned"}else{"active"}).execute(&src).await.unwrap();
        sqlx::query("INSERT INTO public.fund_favorites(user_id,fund_code) VALUES($1,$2)")
            .bind(ids[i])
            .bind(format!("{i:06}"))
            .execute(&src)
            .await
            .unwrap();
    }
    let expected = Inventory {
        users: 3,
        verified: 2,
        favorites: 3,
        owners: 3,
        settings: 0,
    };
    assert_eq!(transfer(&src, &dst, expected, false).await.unwrap(), 3);
    assert_eq!(
        sqlx::query_scalar::<_, i64>("SELECT count(*) FROM jkc_identity.accounts")
            .fetch_one(&dst)
            .await
            .unwrap(),
        0
    );
    assert_eq!(transfer(&src, &dst, expected, true).await.unwrap(), 3);
    let app = configured_router(Some(dst.clone()), Registration::Closed, None);
    for address in &emails[1..] {
        api(
            &app,
            "POST",
            "auth/login",
            "",
            json!({"email":address,"password":pw}),
            401,
        )
        .await;
    }
    api(
        &app,
        "POST",
        "auth/login",
        "",
        json!({"email":emails[0],"password":random()}),
        401,
    )
    .await;
    let cred = json!({"email":emails[0],"password":pw});
    let user = api(&app, "POST", "auth/login", "", cred.clone(), 200).await;
    assert_eq!(user["user"]["id"], json!(ids[0]));
    assert_eq!(user["user"]["role"], "user");
    assert_eq!(
        api(&app, "GET", "watchlist", token(&user), Value::Null, 200).await,
        json!([{"fund_code":"000000"}])
    );
    assert_eq!(transfer(&src, &dst, expected, true).await.unwrap(), 0);
    assert!(sqlx::query_scalar::<_, bool>(
        "SELECT password_hash LIKE '$argon2id$%' FROM jkc_identity.accounts WHERE id=$1"
    )
    .bind(ids[0])
    .fetch_one(&dst)
    .await
    .unwrap());
    api(&app, "POST", "auth/login", "", cred.clone(), 200).await;
    let added = Uuid::from_u128(1);
    let extra = addr();
    sqlx::query("INSERT INTO auth.users(id,email,encrypted_password,email_confirmed_at) VALUES($1,$2,$3,now())")
       .bind(added).bind(&extra).bind(&hash).execute(&src).await.unwrap();
    sqlx::query("INSERT INTO public.profiles(id,email,nickname,role,status) VALUES($1,$2,'new','user','active')")
       .bind(added).bind(&extra).execute(&src).await.unwrap();
    let expanded = Inventory {
        users: 4,
        verified: 3,
        ..expected
    };
    // A conflict after inserting the first UUID rolls back the whole batch.
    sqlx::query("UPDATE public.profiles SET status='banned' WHERE id=$1")
        .bind(ids[0])
        .execute(&src)
        .await
        .unwrap();
    assert!(transfer(&src, &dst, expanded, true).await.is_err());
    assert_eq!(
        sqlx::query_scalar::<_, i64>("SELECT count(*) FROM jkc_identity.accounts")
            .fetch_one(&dst)
            .await
            .unwrap(),
        3
    );
    sqlx::query("UPDATE public.profiles SET status='active' WHERE id=$1")
        .bind(ids[0])
        .execute(&src)
        .await
        .unwrap();
    assert_eq!(transfer(&src, &dst, expanded, true).await.unwrap(), 1);
    let changed = random();
    sqlx::query("UPDATE auth.users SET encrypted_password=$1 WHERE id=$2")
        .bind(bcrypt::hash(&changed, 4).unwrap())
        .bind(ids[0])
        .execute(&src)
        .await
        .unwrap();
    assert!(transfer(&src, &dst, expanded, true).await.is_err());
    sqlx::query("UPDATE auth.users SET encrypted_password=$1 WHERE id=$2")
        .bind(&hash)
        .bind(ids[0])
        .execute(&src)
        .await
        .unwrap();
    sqlx::query("UPDATE public.fund_favorites SET fund_code='000888' WHERE user_id=$1")
        .bind(ids[0])
        .execute(&src)
        .await
        .unwrap();
    assert!(transfer(&src, &dst, expanded, true).await.is_err());
    sqlx::query("UPDATE public.fund_favorites SET fund_code='000000' WHERE user_id=$1")
        .bind(ids[0])
        .execute(&src)
        .await
        .unwrap();
    sqlx::query("DELETE FROM public.profiles WHERE id=$1")
        .bind(added)
        .execute(&src)
        .await
        .unwrap();
    sqlx::query("DELETE FROM auth.users WHERE id=$1")
        .bind(added)
        .execute(&src)
        .await
        .unwrap();
    assert!(transfer(&src, &dst, expected, true).await.is_err());
    // Cutover on a distinct empty database. Neither previous target nor original
    // credentials are overwritten, so routing can be reverted before new writes.
    sqlx::query("UPDATE auth.users SET encrypted_password=$1 WHERE id=$2")
        .bind(bcrypt::hash(&changed, 4).unwrap())
        .bind(ids[0])
        .execute(&src)
        .await
        .unwrap();
    sqlx::query("UPDATE public.fund_favorites SET fund_code='000888' WHERE user_id=$1")
        .bind(ids[0])
        .execute(&src)
        .await
        .unwrap();
    let next = empty_database().await;
    initialize(&next).await;
    assert_eq!(transfer(&src, &next, expected, false).await.unwrap(), 3);
    assert_eq!(transfer(&src, &next, expected, true).await.unwrap(), 3);
    let new_app = configured_router(Some(next), Registration::Closed, None);
    api(&new_app, "POST", "auth/login", "", cred.clone(), 401).await;
    let fresh = api(
        &new_app,
        "POST",
        "auth/login",
        "",
        json!({"email":emails[0],"password":changed}),
        200,
    )
    .await;
    assert_eq!(
        api(
            &new_app,
            "GET",
            "watchlist",
            token(&fresh),
            Value::Null,
            200
        )
        .await,
        json!([{"fund_code":"000888"}])
    );
    let rollback = api(&app, "POST", "auth/login", "", cred, 200).await;
    assert_eq!(
        api(&app, "GET", "watchlist", token(&rollback), Value::Null, 200).await,
        json!([{"fund_code":"000000"}])
    );
}
#[derive(Default)]
struct MemoryBucket(Mutex<std::collections::HashMap<(Uuid, Uuid), Vec<u8>>>);
#[async_trait::async_trait]
impl PrivateAvatars for MemoryBucket {
    async fn put(&self, owner: Uuid, object: Uuid, png: Vec<u8>) -> Result<(), StorageError> {
        self.0.lock().unwrap().insert((owner, object), png);
        Ok(())
    }
    async fn get(&self, owner: Uuid, object: Uuid) -> Result<Vec<u8>, StorageError> {
        self.0
            .lock()
            .unwrap()
            .get(&(owner, object))
            .cloned()
            .ok_or(StorageError)
    }
}
#[tokio::test]
#[cfg(debug_assertions)]
#[ignore = "dedicated loopback database; run serially"]
async fn profile_and_password() {
    let pool = db().await;
    let app = configured_router(
        Some(pool),
        Registration::Synthetic,
        Some(std::sync::Arc::new(MemoryBucket::default())),
    );
    let email = addr();
    let pw = random();
    let creds = json!({"email":email,"password":pw});
    let first = api(&app, "POST", "auth/register", "", creds.clone(), 200).await;
    api(&app, "POST", "auth/register", "", creds.clone(), 409).await;
    let second = api(&app, "POST", "auth/login", "", creds, 200).await;
    let other = api(
        &app,
        "POST",
        "auth/register",
        "",
        json!({"email":addr(),"password":random()}),
        200,
    )
    .await;
    let mut bytes = Vec::new();
    png::Encoder::new(&mut bytes, 1, 1)
        .write_header()
        .unwrap()
        .write_image_data(&[128])
        .unwrap();
    for (method, user, data, status) in [
        ("PUT", &first, vec![1, 2], 400),
        ("PUT", &first, bytes, 200),
        ("GET", &other, vec![], 404),
        ("GET", &second, vec![], 200),
    ] {
        let req = Request::builder()
            .method(method)
            .uri("/api/v1/auth/avatar")
            .header("authorization", format!("Bearer {}", token(user)))
            .header("content-type", "image/png")
            .body(Body::from(data))
            .unwrap();
        let resp = app.clone().oneshot(req).await.unwrap();
        assert_eq!(resp.status(), status);
        if method == "GET" && status == 200 {
            assert_eq!(resp.headers()["content-type"], "image/png")
        }
    }
    let new = random();
    api(
        &app,
        "POST",
        "auth/password",
        token(&first),
        json!({"current_password":random(),"password":new}),
        401,
    )
    .await;
    api(
        &app,
        "POST",
        "auth/password",
        token(&first),
        json!({"current_password":pw,"password":new}),
        200,
    )
    .await;
    for s in [&first, &second] {
        api(&app, "GET", "auth/me", token(s), Value::Null, 401).await;
    }
    api(
        &app,
        "POST",
        "auth/login",
        "",
        json!({"email":email,"password":new}),
        200,
    )
    .await;
}
#[tokio::test]
#[cfg(debug_assertions)]
#[ignore = "dedicated loopback database; run serially"]
async fn management_and_closure() {
    let db = db().await;
    let app = configured_router(Some(db.clone()), Registration::Synthetic, None);
    let pw = random();
    let owner = json!({"email":addr(),"password":pw});
    let one = api(&app, "POST", "auth/register", "", owner.clone(), 200).await;
    let id = serde_json::from_value::<Uuid>(one["user"]["id"].clone()).unwrap();
    let user_pw = random();
    let creds = json!({"email":addr(),"password":user_pw});
    let two = api(&app, "POST", "auth/register", "", creds.clone(), 200).await;
    let target = serde_json::from_value::<Uuid>(two["user"]["id"].clone()).unwrap();
    let path = format!("admin/users/{target}");
    api(&app, "GET", "admin/users", token(&two), Value::Null, 403).await;
    api(
        &app,
        "POST",
        &path,
        token(&two),
        json!({"action":"promote","current_password":user_pw}),
        403,
    )
    .await;
    set_access(&db, id, true, false).await.unwrap();
    api(&app, "GET", "admin/users", token(&one), Value::Null, 401).await;
    let admin = api(&app, "POST", "auth/login", "", owner, 200).await;
    let a = token(&admin);
    api(&app, "GET", "admin/users", a, Value::Null, 200).await;
    api(
        &app,
        "POST",
        "auth/close",
        a,
        json!({"current_password":pw,"confirm":true}),
        409,
    )
    .await;
    api(
        &app,
        "POST",
        &path,
        a,
        json!({"action":"ban","current_password":random()}),
        401,
    )
    .await;
    let mut h = axum::http::HeaderMap::new();
    h.insert(
        "authorization",
        format!("Bearer {}", token(&two)).parse().unwrap(),
    );
    assert_eq!(authenticate(&db, &h).await.unwrap().id, target);
    assert!(require_admin(&db, &h).await.is_err());
    for action in ["revoke", "ban", "unban", "promote", "demote"] {
        api(
            &app,
            "POST",
            &path,
            a,
            json!({"action":action,"current_password":pw}),
            200,
        )
        .await;
        assert!(authenticate(&db, &h).await.is_err());
        if action == "ban" {
            api(&app, "POST", "auth/login", "", creds.clone(), 401).await;
        }
        if action == "promote" {
            let fresh = api(&app, "POST", "auth/login", "", creds.clone(), 200).await;
            h.insert(
                "authorization",
                format!("Bearer {}", token(&fresh)).parse().unwrap(),
            );
            assert!(require_admin(&db, &h).await.is_ok());
        }
    }
    let live = api(&app, "POST", "auth/login", "", creds.clone(), 200).await;
    api(
        &app,
        "POST",
        "auth/close",
        token(&live),
        json!({"current_password":user_pw,"confirm":false}),
        400,
    )
    .await;
    api(
        &app,
        "POST",
        "auth/close",
        token(&live),
        json!({"current_password":user_pw,"confirm":true}),
        200,
    )
    .await;
    api(&app, "GET", "auth/me", token(&live), Value::Null, 401).await;
    api(&app, "POST", "auth/login", "", creds.clone(), 401).await;
    api(&app, "POST", "auth/register", "", creds, 409).await;
    api(
        &app,
        "POST",
        &path,
        a,
        json!({"action":"unban","current_password":pw}),
        404,
    )
    .await;
    assert_eq!(
        sqlx::query_scalar::<_, i64>("SELECT count(*) FROM jkc_identity.audit WHERE target_id=$1")
            .bind(target)
            .fetch_one(&db)
            .await
            .unwrap(),
        6
    );
}
struct Failed;
#[async_trait::async_trait]
impl VerificationMail for Failed {
    async fn send(&self, _: &str, _: Purpose, _: &str) -> Result<(), DeliveryError> {
        Err(DeliveryError)
    }
}
#[tokio::test]
#[ignore = "dedicated loopback database; run serially"]
async fn mail_limits_expiration_and_retry() {
    use cloud::dispatch_pending;
    let db = empty_database().await;
    initialize(&db).await;
    let app = configured_router(Some(db.clone()), Registration::Verify, None);
    let email = addr();
    let creds = json!({"email":email,"password":random()});
    let mail = Sink::default();
    api(&app, "POST", "auth/register", "", creds.clone(), 200).await;
    assert_eq!(dispatch_pending(&db, &mail, false).await.unwrap(), 0);
    assert_eq!(dispatch_pending(&db, &Failed, true).await.unwrap(), 0);
    api(&app, "POST", "auth/register", "", creds.clone(), 200).await;
    assert_eq!(dispatch_pending(&db, &mail, true).await.unwrap(), 0);
    sqlx::query("UPDATE jkc_identity.enrollment SET next_attempt=now()")
        .execute(&db)
        .await
        .unwrap();
    assert_eq!(dispatch_pending(&db, &mail, true).await.unwrap(), 1);
    let expired = mail.take();
    sqlx::query("UPDATE jkc_identity.enrollment SET requested_at=now()-interval '16 minutes',expires_at=now()-interval '1 second'").execute(&db).await.unwrap();
    api(
        &app,
        "POST",
        "auth/verify",
        "",
        json!({"token":expired,"password":random()}),
        401,
    )
    .await;
    api(&app, "POST", "auth/register", "", creds.clone(), 200).await;
    assert_eq!(dispatch_pending(&db, &mail, true).await.unwrap(), 1);
    api(
        &app,
        "POST",
        "auth/verify",
        "",
        json!({"token":mail.take(),"password":creds["password"]}),
        200,
    )
    .await;
    let active = api(&app, "POST", "auth/login", "", creds, 200).await;
    let request = json!({"email":email});
    api(&app, "POST", "auth/recover", "", request.clone(), 200).await;
    for _ in 0..3 {
        assert_eq!(dispatch_pending(&db, &Failed, false).await.unwrap(), 0);
        sqlx::query("UPDATE jkc_identity.recovery SET next_attempt=now()")
            .execute(&db)
            .await
            .unwrap();
    }
    api(&app, "POST", "auth/recover", "", request.clone(), 200).await;
    assert_eq!(dispatch_pending(&db, &mail, false).await.unwrap(), 0);
    sqlx::query("UPDATE jkc_identity.recovery SET requested_at=now()-interval '31 minutes'")
        .execute(&db)
        .await
        .unwrap();
    api(&app, "POST", "auth/recover", "", request.clone(), 200).await;
    assert_eq!(dispatch_pending(&db, &mail, false).await.unwrap(), 1);
    let expired = mail.take();
    sqlx::query("UPDATE jkc_identity.recovery SET requested_at=now()-interval '16 minutes',expires_at=now()-interval '1 second'").execute(&db).await.unwrap();
    api(
        &app,
        "POST",
        "auth/reset",
        "",
        json!({"token":expired,"password":random()}),
        401,
    )
    .await;
    api(&app, "POST", "auth/recover", "", request, 200).await;
    assert_eq!(dispatch_pending(&db, &mail, false).await.unwrap(), 1);
    let password = random();
    api(
        &app,
        "POST",
        "auth/reset",
        "",
        json!({"token":mail.take(),"password":password}),
        200,
    )
    .await;
    api(&app, "GET", "auth/me", token(&active), Value::Null, 401).await;
    api(
        &app,
        "POST",
        "auth/login",
        "",
        json!({"email":email,"password":password}),
        200,
    )
    .await;
}
// Real, independent PostgreSQL logins in a dedicated loopback-only fixture.
// Use no inherited admin session or SET ROLE. Do not log statements or records.
async fn isolated_role(db: &PgPool, grants: &str) -> PgPool {
    let role = format!("fixture_{}", Uuid::new_v4().simple());
    let name: String = sqlx::query_scalar("SELECT current_database()")
        .fetch_one(db)
        .await
        .unwrap();
    assert!(name.starts_with("synthetic_"));
    let ddl=format!("CREATE ROLE {role} LOGIN NOSUPERUSER NOINHERIT NOCREATEDB NOCREATEROLE NOREPLICATION NOBYPASSRLS CONNECTION LIMIT 2;
 GRANT CONNECT ON DATABASE {name} TO {role};
 GRANT USAGE ON SCHEMA jkc_identity TO {role}; {}",grants.replace("@role",&role));
    sqlx::raw_sql(&ddl)
        .execute(db)
        .await
        .expect("synthetic grant");
    sqlx::postgres::PgPoolOptions::new()
        .max_connections(1)
        .connect(&format!("postgresql://{role}@127.0.0.1:55433/{name}"))
        .await
        .expect("synthetic role")
}
async fn denied(db: &PgPool, sql: &str) {
    let result = sqlx::query(sql).execute(db).await;
    let err = result.expect_err("unexpected authorization");
    assert!(err
        .as_database_error()
        .is_some_and(|e| e.code().as_deref() == Some("42501")));
}

#[tokio::test]
#[ignore = "dedicated loopback database; run serially"]
async fn separate_service_and_delivery_roles() {
    let db = empty_database().await;
    // Same seven-table baseline as the candidate. Do not assume 0002 or administrator rights.
    sqlx::raw_sql(include_str!("../migrations/0001_identity.sql"))
        .execute(&db)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../migrations/0003_sync_mail.sql"))
        .execute(&db)
        .await
        .unwrap();
    sqlx::raw_sql("REVOKE CREATE ON SCHEMA public FROM PUBLIC")
        .execute(&db)
        .await
        .unwrap();
    let login_grants="GRANT SELECT(id,email,nickname,password_hash,state,role,avatar_id),UPDATE(password_hash,last_login)
 ON jkc_identity.accounts TO @role;
 GRANT SELECT,INSERT,DELETE ON jkc_identity.sessions TO @role;
 GRANT SELECT,INSERT(fund_code,account_id),DELETE ON jkc_identity.watchlist TO @role;
 GRANT SELECT,INSERT(account_id,prefs),UPDATE(prefs) ON jkc_identity.settings TO @role;";
    let candidate = isolated_role(&db, login_grants).await;
    let public = configured_router(Some(candidate.clone()), Registration::Closed, None);
    let original = addr();
    let old_pw = random()[..9].to_owned();
    let hash = bcrypt::hash(&old_pw, 4).unwrap();
    let legacy: migration::LegacyUser = serde_json::from_value(json!({
    "id":Uuid::new_v4(),"email":original,"nickname":"","role":"admin","status":"active",
    "fund_favorites":[{"fund_code":"000001"}],"user_watchlist":[]
    }))
    .unwrap();
    let mut tx = db.begin().await.unwrap();
    migration::insert(&mut tx, &legacy, Some(&hash))
        .await
        .unwrap();
    tx.commit().await.unwrap();
    let account = api(
        &public,
        "POST",
        "auth/login",
        "",
        json!({"email":original,"password":old_pw}),
        200,
    )
    .await;
    let t = token(&account);
    let prefs = json!({"dark_mode":"dark","default_page":"lof","page_size":50,"show_suspended":true,"columns_config":null});
    for _ in 0..2 {
        api(&public, "PUT", "settings", t, prefs.clone(), 200).await;
    }
    assert!(api(&public, "GET", "settings", t, Value::Null, 200).await == prefs);
    api(
        &public,
        "POST",
        "watchlist",
        t,
        json!({"fund_code":"000002"}),
        200,
    )
    .await;
    api(&public, "DELETE", "watchlist/000002", t, Value::Null, 200).await;
    assert_eq!(account["user"]["role"], "user");
    assert_eq!(
        api(&public, "GET", "watchlist", t, Value::Null, 200)
            .await
            .as_array()
            .unwrap()
            .len(),
        1
    );
    assert!(sqlx::query_scalar::<_, bool>(
        "SELECT password_hash LIKE '$argon2id$%' FROM jkc_identity.accounts WHERE id=$1"
    )
    .bind(legacy.id)
    .fetch_one(&db)
    .await
    .unwrap());
    let email = addr();
    let credentials = json!({"email":email,"password":random()});
    api(
        &public,
        "POST",
        "auth/register",
        "",
        credentials.clone(),
        403,
    )
    .await;
    api(
        &public,
        "POST",
        "auth/recover",
        "",
        json!({"email":original}),
        503,
    )
    .await;
    api(&public, "GET", "admin/users", t, Value::Null, 403).await;
    api(&public, "GET", "auth/avatar", t, Value::Null, 503).await;
    api(&public, "POST", "auth/logout", t, Value::Null, 200).await;
    api(&public, "GET", "auth/me", t, Value::Null, 401).await;
    let incorrect = configured_router(Some(candidate.clone()), Registration::Verify, None);
    api(
        &incorrect,
        "POST",
        "auth/register",
        "",
        credentials.clone(),
        503,
    )
    .await;
    let web=isolated_role(&db,&format!("{login_grants}
 GRANT INSERT(id,email,password_hash,state) ON jkc_identity.accounts TO @role;
 GRANT SELECT(email,digest,expires_at,requested_at),INSERT(email),UPDATE(requested_at,digest,expires_at,attempts,next_attempt),DELETE ON jkc_identity.enrollment TO @role;
 GRANT SELECT(account_id,digest,expires_at,requested_at),INSERT(account_id),UPDATE(requested_at,digest,expires_at,attempts,next_attempt),DELETE ON jkc_identity.recovery TO @role;")).await;
    let mail=isolated_role(&db,"GRANT SELECT(id,email,state) ON jkc_identity.accounts TO @role;
 GRANT SELECT,UPDATE(digest,expires_at,attempts,next_attempt) ON jkc_identity.enrollment,jkc_identity.recovery TO @role;").await;
    for client in [&candidate, &web, &mail] {
        denied(
            client,
            "SELECT source_revision FROM jkc_identity.legacy LIMIT 0",
        )
        .await;
        denied(
            client,
            "UPDATE jkc_identity.accounts SET role='admin' WHERE false",
        )
        .await;
        denied(
            client,
            "UPDATE jkc_identity.accounts SET state='active' WHERE false",
        )
        .await;
        denied(client, "CREATE TABLE jkc_identity.disallowed(i integer)").await;
    }
    denied(
        &candidate,
        "INSERT INTO jkc_identity.accounts(id) SELECT NULL::uuid WHERE false",
    )
    .await;
    denied(
        &mail,
        "SELECT password_hash FROM jkc_identity.accounts LIMIT 0",
    )
    .await;
    denied(&mail, "SELECT digest FROM jkc_identity.sessions LIMIT 0").await;
    denied(
        &mail,
        "SELECT fund_code FROM jkc_identity.watchlist LIMIT 0",
    )
    .await;
    denied(
        &mail,
        "UPDATE jkc_identity.accounts SET password_hash=NULL WHERE false",
    )
    .await;
    denied(&mail, "DELETE FROM jkc_identity.recovery WHERE false").await;
    let app = configured_router(Some(web.clone()), Registration::Verify, None);
    let sink = Sink::default();
    api(&app, "POST", "auth/register", "", credentials.clone(), 200).await;
    api(&app, "POST", "auth/login", "", credentials.clone(), 401).await;
    assert_eq!(
        cloud::dispatch_pending(&mail, &sink, true).await.unwrap(),
        1
    );
    api(
        &app,
        "POST",
        "auth/verify",
        "",
        json!({"token":sink.take(),"password":credentials["password"]}),
        200,
    )
    .await;
    let session = api(&app, "POST", "auth/login", "", credentials.clone(), 200).await;
    api(
        &app,
        "POST",
        "auth/recover",
        "",
        json!({"email":email}),
        200,
    )
    .await;
    assert_eq!(
        cloud::dispatch_pending(&mail, &sink, false).await.unwrap(),
        1
    );
    let next = random();
    api(
        &app,
        "POST",
        "auth/reset",
        "",
        json!({"token":sink.take(),"password":next}),
        200,
    )
    .await;
    api(&app, "GET", "auth/me", token(&session), Value::Null, 401).await;
    api(&app, "POST", "auth/login", "", credentials, 401).await;
    api(
        &app,
        "POST",
        "auth/login",
        "",
        json!({"email":email,"password":next}),
        200,
    )
    .await;
}

#[tokio::test]
#[ignore = "dedicated loopback database; run serially"]
async fn offline_restore_requires_latest_security_state() {
    let admin = db().await;
    let original = empty_database().await;
    initialize(&original).await;
    let name: String = sqlx::query_scalar("SELECT current_database()")
        .fetch_one(&original)
        .await
        .unwrap();
    assert!(
        name.starts_with("synthetic_")
            && name.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')
    );
    let app = configured_router(Some(original.clone()), Registration::Synthetic, None);
    let pw = random();
    let new = random();
    let address = addr();
    let c = json!({"email":address,"password":pw});
    let closed = json!({"email":addr(),"password":random()});
    let first = api(&app, "POST", "auth/register", "", c.clone(), 200).await;
    let second = api(&app, "POST", "auth/register", "", closed.clone(), 200).await;
    let id = serde_json::from_value::<Uuid>(first["user"]["id"].clone()).unwrap();
    sqlx::query("UPDATE jkc_identity.accounts SET role='admin' WHERE id=$1")
        .bind(id)
        .execute(&original)
        .await
        .unwrap();
    sqlx::query("INSERT INTO jkc_identity.watchlist(account_id,fund_code) VALUES ($1,'000001')")
        .bind(id)
        .execute(&original)
        .await
        .unwrap();
    sqlx::query("INSERT INTO jkc_identity.settings(account_id,prefs) VALUES ($1,$2)")
        .bind(id)
        .bind(json!({"page_size":40}))
        .execute(&original)
        .await
        .unwrap();
    original.close().await;
    let stale = format!("stale_{}", Uuid::new_v4().simple());
    sqlx::query(&format!("CREATE DATABASE {stale} TEMPLATE {name}"))
        .execute(&admin)
        .await
        .unwrap();
    let connect = |n: &str| format!("postgresql://postgres@127.0.0.1:55433/{n}");
    let live = PgPool::connect(&connect(&name)).await.unwrap();
    let app = configured_router(Some(live.clone()), Registration::Closed, None);
    api(
        &app,
        "POST",
        "auth/password",
        token(&first),
        json!({"current_password":pw,"password":new}),
        200,
    )
    .await;
    api(
        &app,
        "POST",
        "auth/close",
        token(&second),
        json!({"current_password":closed["password"],"confirm":true}),
        200,
    )
    .await;
    let changed = json!({"email":address,"password":new});
    let active = api(&app, "POST", "auth/login", "", changed.clone(), 200).await;
    api(
        &app,
        "POST",
        "auth/recover",
        "",
        json!({"email":address}),
        200,
    )
    .await;
    sqlx::query("INSERT INTO jkc_identity.enrollment(email) VALUES($1)")
        .bind(addr())
        .execute(&live)
        .await
        .unwrap();
    live.close().await;
    let reconciled = format!("reconciled_{}", Uuid::new_v4().simple());
    sqlx::query(&format!("CREATE DATABASE {reconciled} TEMPLATE {name}"))
        .execute(&admin)
        .await
        .unwrap();
    sqlx::query("CREATE ROLE jkc_restore NOLOGIN NOINHERIT")
        .execute(&admin)
        .await
        .unwrap();
    for candidate in [&stale, &reconciled] {
        let pool = PgPool::connect(&connect(candidate)).await.unwrap();
        sqlx::raw_sql("GRANT USAGE ON SCHEMA jkc_identity TO jkc_restore;
            GRANT DELETE ON jkc_identity.sessions,jkc_identity.recovery,jkc_identity.enrollment TO jkc_restore;").execute(&pool).await.unwrap();
        let mut tx = pool.begin().await.unwrap();
        sqlx::query("SET LOCAL ROLE jkc_restore")
            .execute(&mut *tx)
            .await
            .unwrap();
        let result: (bool, i64, i64, i64) =
            sqlx::query_as(include_str!("../ops/quarantine-restore.sql"))
                .bind(candidate)
                .fetch_one(&mut *tx)
                .await
                .unwrap();
        tx.commit().await.unwrap();
        let ok:bool=sqlx::query_scalar("SELECT
            (SELECT count(*) FROM jkc_identity.accounts)=2
            AND EXISTS(SELECT FROM jkc_identity.accounts WHERE id=$1 AND role='admin' AND state='active')
            AND EXISTS(SELECT FROM jkc_identity.watchlist WHERE account_id=$1 AND fund_code='000001')
            AND EXISTS(SELECT FROM jkc_identity.settings WHERE account_id=$1 AND prefs->>'page_size'='40')
            AND EXISTS(SELECT FROM jkc_identity.account_closures c JOIN jkc_identity.accounts a ON a.id=c.account_id WHERE a.state='banned' AND a.password_hash IS NULL)
            AND NOT EXISTS(SELECT FROM jkc_identity.sessions)
            AND NOT EXISTS(SELECT FROM jkc_identity.recovery)
            AND NOT EXISTS(SELECT FROM jkc_identity.enrollment)").bind(id).fetch_one(&pool).await.unwrap();
        if candidate == &stale {
            assert_eq!(result, (true, 2, 0, 0));
            assert!(!ok);
            continue; // Never route a stale candidate.
        }
        assert!(ok);
        assert_eq!(result, (true, 1, 1, 1));
        let app = configured_router(Some(pool), Registration::Closed, None);
        for session in [&first, &second, &active] {
            api(&app, "GET", "auth/me", token(session), Value::Null, 401).await;
        }
        for old in [&c, &closed] {
            api(&app, "POST", "auth/login", "", old.clone(), 401).await;
        }
        api(&app, "POST", "auth/login", "", changed.clone(), 200).await;
    }
}
