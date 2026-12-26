#![cfg(all(feature = "accounts", target_os = "linux"))]
use axum::{
    body::{to_bytes, Body},
    http::Request,
    Router,
};
use jkc_server::{mode_router, Mode};
use serde_json::{json, Value};
use sqlx::{postgres::PgConnectOptions, ConnectOptions};
use tower::ServiceExt;
use uuid::Uuid;
async fn call(
    app: &Router,
    method: &str,
    path: &str,
    token: &str,
    body: Value,
    expected: u16,
) -> Value {
    let mut req = Request::builder()
        .uri(format!("/api/v1/{path}"))
        .method(method)
        .header("content-type", "application/json");
    if !token.is_empty() {
        req = req.header("authorization", format!("Bearer {token}"))
    }
    let res = app
        .clone()
        .oneshot(req.body(Body::from(body.to_string())).unwrap())
        .await
        .unwrap();
    assert_eq!(res.status().as_u16(), expected, "{method} {path}");
    serde_json::from_slice(&to_bytes(res.into_body(), 32768).await.unwrap()).unwrap()
}
#[tokio::test]
#[ignore = "requires test-isolation.sh private Linux fixture"]
async fn personal_account() {
    assert_eq!(
        std::env::var("JKC_TEST_NAMESPACE").as_deref(),
        Ok("isolated-fixture")
    );
    for ns in ["mnt", "net"] {
        assert_ne!(
            std::fs::read_link(format!("/proc/self/ns/{ns}")).unwrap(),
            std::path::PathBuf::from(std::env::var(format!("JKC_HOST_{ns}")).unwrap())
        );
    }
    let opts = PgConnectOptions::new_without_pgpass()
        .socket("/run/jkc-identity")
        .port(55439)
        .username("jkc_seed")
        .database("jkc_identity")
        .disable_statement_logging();
    let mut seed = opts.connect().await.unwrap();
    assert!(sqlx::query_scalar::<_, bool>(
        "SELECT current_setting('cluster_name')='jkc_test_accounts' AND inet_server_addr() IS NULL"
    )
    .fetch_one(&mut seed)
    .await
    .unwrap());
    let password = Uuid::new_v4().to_string();
    let changed = Uuid::new_v4().to_string();
    let addr = "account@example.invalid";
    sqlx::query("INSERT INTO jkc_identity.accounts(id,email,state,password_hash) VALUES(gen_random_uuid(),$1,'active',$2)").bind(addr).bind(bcrypt::hash(&password,4).unwrap()).execute(&mut seed).await.unwrap();
    drop(seed);
    let mode = Mode::parse(Some("accounts")).unwrap();
    let pool = mode
        .pool("postgresql://jkc_accounts@localhost:55439/jkc_identity?host=/run/jkc-identity")
        .unwrap();
    assert!(mode.ready(&pool).await);
    let app = mode_router(Some(pool.clone()), None, mode).unwrap();
    for (method, path, status) in [
        ("GET", "funds", 404),
        ("GET", "admin/users", 404),
        ("POST", "auth/register", 403),
        ("POST", "auth/verify", 403),
        ("POST", "auth/recover", 503),
        ("POST", "auth/reset", 503),
    ] {
        call(&app, method, path, "", Value::Null, status).await;
    }
    let first = call(
        &app,
        "POST",
        "auth/login",
        "",
        json!({"email":addr,"password":password}),
        200,
    )
    .await;
    let token = first["data"]["token"].as_str().unwrap();
    call(&app, "GET", "auth/avatar", token, Value::Null, 503).await;
    call(
        &app,
        "PATCH",
        "auth/me",
        token,
        json!({"nickname":"fixture"}),
        200,
    )
    .await;
    call(
        &app,
        "POST",
        "auth/password",
        token,
        json!({"current_password":password,"password":changed}),
        200,
    )
    .await;
    call(&app, "GET", "auth/me", token, Value::Null, 401).await;
    let second = call(
        &app,
        "POST",
        "auth/login",
        "",
        json!({"email":addr,"password":changed}),
        200,
    )
    .await;
    let token = second["data"]["token"].as_str().unwrap();
    call(
        &app,
        "POST",
        "auth/close",
        token,
        json!({"current_password":changed,"confirm":true}),
        200,
    )
    .await;
    call(&app, "GET", "auth/me", token, Value::Null, 401).await;
    call(
        &app,
        "POST",
        "auth/login",
        "",
        json!({"email":addr,"password":changed}),
        401,
    )
    .await;
    pool.close().await;
}
