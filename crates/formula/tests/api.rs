use axum::{
    body::{to_bytes, Body},
    http::Request,
    Router,
};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use sqlx::PgPool;
use tower::ServiceExt;
use uuid::Uuid;

async fn call(app: &Router, who: &str, method: &str, path: &str, body: Value) -> (u16, Value) {
    let mut req = Request::builder()
        .method(method)
        .uri(format!("/api/v1/formulas{path}"))
        .header("content-type", "application/json");
    if !who.is_empty() {
        req = req.header("authorization", format!("Bearer {who}"))
    }
    let out = app
        .clone()
        .oneshot(req.body(Body::from(body.to_string())).unwrap())
        .await
        .unwrap();
    let status = out.status().as_u16();
    let data: Value =
        serde_json::from_slice(&to_bytes(out.into_body(), 512_000).await.unwrap()).unwrap();
    assert_eq!(data["code"], if status == 200 { 0 } else { status });
    (status, data["data"].clone())
}
async fn expect(
    app: &Router,
    who: &str,
    method: &str,
    path: &str,
    body: Value,
    status: u16,
) -> Value {
    let (got, data) = call(app, who, method, path, body).await;
    assert_eq!(got, status, "{method} {path}");
    data
}

#[tokio::test]
async fn unavailable() {
    expect(&jkc_formula::router(None), "", "GET", "", Value::Null, 503).await;
}

async fn synthetic(db: &PgPool) -> (Uuid, String) {
    let id = Uuid::new_v4();
    let token = format!("{}{}", Uuid::new_v4().simple(), Uuid::new_v4().simple());
    let digest = Sha256::digest(token.as_bytes()).to_vec();
    sqlx::query("INSERT INTO jkc_identity.accounts(id,email,state,password_hash) VALUES ($1,$2,'active','disabled-test-login')")
        .bind(id).bind(format!("{id}@example.invalid")).execute(db).await.unwrap();
    sqlx::query("INSERT INTO jkc_identity.sessions(digest,account_id,expires_at) VALUES($1,$2,clock_timestamp()+interval '5 minutes')")
        .bind(digest).bind(id).execute(db).await.unwrap();
    (id, token)
}
#[tokio::test]
#[ignore = "isolated loopback jkc_market only"]
async fn formulas_postgres() {
    let db = PgPool::connect("postgresql://postgres@127.0.0.1:55432/jkc_market?sslmode=disable")
        .await
        .unwrap();
    assert!(sqlx::query_scalar::<_, bool>(
        "SELECT current_database()='jkc_market' AND inet_server_addr()='127.0.0.1'::inet"
    )
    .fetch_one(&db)
    .await
    .unwrap());
    sqlx::raw_sql(include_str!("../../identity/migrations/0001_identity.sql"))
        .execute(&db)
        .await
        .unwrap();
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&db)
        .await
        .unwrap();
    let (a, one) = synthetic(&db).await;
    let (b, two) = synthetic(&db).await;
    let app = jkc_formula::router(Some(db.clone()));
    let x = one.as_str();
    let y = two.as_str();
    expect(&app, "", "GET", "", Value::Null, 401).await;
    expect(
        &app,
        x,
        "POST",
        "",
        json!({"user_id":b,"name":"x","expression":"1"}),
        422,
    )
    .await;
    let group = expect(&app, x, "POST", "/groups", json!({"name":"分组"}), 200).await;
    let gid = group["id"].as_i64().unwrap();
    let gpath = format!("/groups/{gid}");
    expect(&app, x, "PUT", &gpath, json!({"name":"更新"}), 200).await;
    assert_eq!(
        expect(&app, x, "GET", "/groups", Value::Null, 200).await[0]["name"],
        "更新"
    );
    expect(&app, y, "PUT", &gpath, json!({"name":"other"}), 404).await;
    expect(&app, y, "DELETE", &gpath, Value::Null, 404).await;
    let payload =
        json!({"group_id":gid,"name":"a","expression":"close/nav-1","description":"original"});
    expect(&app, y, "POST", "", payload.clone(), 404).await;
    let f = expect(&app, x, "POST", "", payload.clone(), 200).await;
    assert!(f.get("user_id").is_none());
    expect(&app, x, "POST", "", payload, 409).await;
    let path = format!("/{}", f["id"]);
    let path1 = format!("{path}?version=1");
    expect(&app, y, "GET", &path, Value::Null, 404).await;
    expect(&app, y, "DELETE", &path, Value::Null, 404).await;
    expect(&app, y, "PUT", &path1, json!({"name":"edit"}), 404).await;
    assert_eq!(
        expect(&app, y, "GET", "", Value::Null, 200).await,
        json!([])
    );
    let dep = expect(
        &app,
        x,
        "POST",
        "",
        json!({"name":"b","expression":"a*2"}),
        200,
    )
    .await;
    expect(&app, x, "PUT", &path1, json!({"expression":"b"}), 422).await;
    expect(&app, x, "DELETE", &path, Value::Null, 422).await;
    let (r1, r2) = tokio::join!(
        call(&app, x, "PUT", &path1, json!({"expression":"nav"})),
        call(&app, x, "PUT", &path1, json!({"expression":"close"}))
    );
    let mut results = [r1.0, r2.0];
    results.sort();
    assert_eq!(results, [200, 409]);
    let after = expect(&app, x, "GET", &path, Value::Null, 200).await;
    assert_eq!(after["version"], 2);
    assert_eq!(after["description"], "original");
    expect(&app, x, "DELETE", &gpath, Value::Null, 200).await;
    let after = expect(&app, x, "GET", &path, Value::Null, 200).await;
    assert!(after["group_id"].is_null());
    assert_eq!(after["version"], 3);
    for i in 0..8 {
        expect(
            &app,
            x,
            "POST",
            "",
            json!({"name":format!("test{i}"),"expression":"1"}),
            200,
        )
        .await;
    }
    expect(
        &app,
        x,
        "POST",
        "",
        json!({"name":"excess","expression":"1"}),
        422,
    )
    .await;
    assert_eq!(
        expect(&app, x, "GET", "", Value::Null, 200)
            .await
            .as_array()
            .unwrap()
            .len(),
        10
    );
    expect(
        &app,
        x,
        "DELETE",
        &format!("/{}", dep["id"]),
        Value::Null,
        200,
    )
    .await;
    expect(&app, x, "DELETE", &path, Value::Null, 200).await;
    sqlx::query("UPDATE jkc_identity.accounts SET state='banned' WHERE id=$1")
        .bind(a)
        .execute(&db)
        .await
        .unwrap();
    expect(&app, x, "GET", "", Value::Null, 401).await;
    sqlx::query("DELETE FROM jkc_identity.sessions WHERE account_id=ANY($1)")
        .bind(vec![a, b])
        .execute(&db)
        .await
        .unwrap();
    sqlx::query("DELETE FROM jkc_identity.accounts WHERE id=ANY($1)")
        .bind(vec![a, b])
        .execute(&db)
        .await
        .unwrap();
}
