use axum::{
    body::{to_bytes, Body},
    http::Request,
    Router,
};
use serde_json::{json, Value};
use sqlx::postgres::{PgConnectOptions, PgPoolOptions, PgSslMode};
use tower::ServiceExt;
use uuid::Uuid;

async fn call(
    app: &Router,
    method: &str,
    path: &str,
    bearer: &str,
    body: Value,
    expected: u16,
) -> Value {
    let req = Request::builder()
        .uri(format!("/api/v1/{path}"))
        .method(method)
        .header("authorization", format!("Bearer {bearer}"))
        .header("content-type", "application/json")
        .body(Body::from(body.to_string()))
        .unwrap();
    let res = app.clone().oneshot(req).await.unwrap();
    assert_eq!(res.status().as_u16(), expected, "{path}");
    let v: Value =
        serde_json::from_slice(&to_bytes(res.into_body(), 65536).await.unwrap()).unwrap();
    assert_eq!(v["code"], if expected == 200 { 0 } else { expected });
    v["data"].clone()
}
#[tokio::test]
async fn disabled_dependencies() {
    let app = jkc_operations::router(None);
    for path in ["alerts", "admin/monitor", "diagnostics"] {
        call(&app, "GET", path, "", Value::Null, 503).await;
    }
}
#[tokio::test]
#[ignore = "private synthetic jkc_server on loopback only"]
async fn private_alerts_and_admin() -> Result<(), sqlx::Error> {
    let opts = PgConnectOptions::new_without_pgpass()
        .host("127.0.0.1")
        .port(55432)
        .username("postgres")
        .database("jkc_server")
        .ssl_mode(PgSslMode::Disable);
    let db = PgPoolOptions::new()
        .max_connections(2)
        .connect_with(opts)
        .await?;
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&db)
        .await?;
    let app = jkc_operations::configured_router(Some(db.clone()), true);
    let mut tokens = vec![];
    let mut ids = vec![];
    for role in ["user", "admin"] {
        let id = Uuid::new_v4();
        let token = format!("{}{}", Uuid::new_v4().simple(), Uuid::new_v4().simple());
        sqlx::query("INSERT INTO jkc_identity.accounts(id,email,state,password_hash,role) VALUES ($1,$2,'active','disabled',$3)")
            .bind(id).bind(format!("{id}@example.invalid")).bind(role).execute(&db).await?;
        sqlx::query("INSERT INTO jkc_identity.sessions(digest,account_id,expires_at) VALUES(sha256(convert_to($1,'UTF8')),$2,now()+interval '2 minutes')")
            .bind(&token).bind(id).execute(&db).await?;
        tokens.push(token);
        ids.push(id);
    }
    let (user, admin) = (&tokens[0], &tokens[1]);
    let code = format!("{:06}", ids[0].as_u128() % 1000000);
    sqlx::query("INSERT INTO public.fund_info(code,name,market) VALUES($1,'synthetic','SH')")
        .bind(&code)
        .execute(&db)
        .await?;
    sqlx::query("INSERT INTO public.fund_daily(code,trade_date,close,nav,premium_rate,nav_date) VALUES($1,(now() AT TIME ZONE 'Asia/Shanghai')::date,1.1,1,10,(now() AT TIME ZONE 'Asia/Shanghai')::date)").bind(&code).execute(&db).await?;
    let null = Value::Null;
    call(&app, "GET", "alerts", "", null.clone(), 401).await;
    call(
        &app,
        "POST",
        "admin/ops/mv-refresh",
        user,
        null.clone(),
        403,
    )
    .await;
    call(
        &app,
        "POST",
        "admin/ops/mv-refresh",
        admin,
        null.clone(),
        200,
    )
    .await;
    call(
        &app,
        "GET",
        "admin/diagnose/redis",
        admin,
        null.clone(),
        503,
    )
    .await;
    call(
        &app,
        "POST",
        "admin/ops/cache-clear",
        admin,
        null.clone(),
        503,
    )
    .await;
    let log = call(&app, "GET", "admin/audit-log", admin, null.clone(), 200).await;
    assert_eq!(log[0]["status"], "unavailable");
    let data = json!({"name":"test","fund_code":code,"condition":{"op":"and","conditions":[{"field":"premium_rate","op":">","value":5},{"field":"price","op":"<=","value":1.1}]}});
    let mut prohibited = data.clone();
    prohibited["email"] = json!("example@example.invalid");
    call(&app, "POST", "alerts", user, prohibited, 503).await;
    let row = call(&app, "POST", "alerts", user, data, 200).await;
    let path = format!("alerts/{}", row["id"]);
    let toggle = format!("{path}/toggle");
    assert_eq!(
        call(&app, "GET", "alerts", admin, null.clone(), 200).await,
        json!([])
    );
    call(&app, "DELETE", &path, admin, null.clone(), 404).await;
    call(&app, "PUT", &toggle, admin, json!({"is_active":false}), 404).await;
    call(&app, "PUT", &toggle, user, json!({"is_active":false}), 200).await;
    let cursor = row["id"].as_i64().unwrap() - 1;
    assert_eq!(jkc_operations::evaluate_batch(&db, cursor).await?.1, 0);
    call(&app, "PUT", &toggle, user, json!({"is_active":true}), 200).await;
    assert_eq!(jkc_operations::evaluate_batch(&db, cursor).await?.1, 1);
    assert_eq!(jkc_operations::evaluate_batch(&db, cursor).await?.1, 0);
    // Freeze Shanghai time in this isolated transaction; no actual notification side effects.
    let mut tx = db.begin().await?;
    sqlx::query(
        "UPDATE jkc_ops.alerts SET last_trade_date=NULL,updated_at='2026-06-12 01:00Z' WHERE id=$1",
    )
    .bind(cursor + 1)
    .execute(&mut *tx)
    .await?;
    sqlx::query(
        "UPDATE public.fund_daily SET trade_date='2026-06-12',nav_date='2026-06-12' WHERE code=$1",
    )
    .bind(&code)
    .execute(&mut *tx)
    .await?;
    sqlx::query("REFRESH MATERIALIZED VIEW public.fund_snapshot")
        .execute(&mut *tx)
        .await?;
    let fixed = include_str!("../src/evaluate.sql").replace(
        "(now() AT TIME ZONE 'Asia/Shanghai')",
        "timestamp '2026-06-13 08:32'",
    );
    for bad in [
        "nav_date=NULL",
        "nav_date='2026-06-11'",
        "nav_date='2026-06-13'",
        "nav_type='estimated'",
        "close=0.9",
        "premium_rate=10.0001",
        "nav=0",
        "close=0",
    ] {
        sqlx::query("SAVEPOINT invalid_input")
            .execute(&mut *tx)
            .await?;
        sqlx::query(&format!("UPDATE public.fund_daily SET {bad} WHERE code=$1"))
            .bind(&code)
            .execute(&mut *tx)
            .await?;
        sqlx::query("REFRESH MATERIALIZED VIEW public.fund_snapshot")
            .execute(&mut *tx)
            .await?;
        let r: (i64, i64, i64, i64) = sqlx::query_as(&fixed)
            .bind(cursor)
            .fetch_one(&mut *tx)
            .await?;
        assert_eq!((r.1, r.2, r.3), (0, 1, 0), "{bad}");
        sqlx::query("ROLLBACK TO SAVEPOINT invalid_input")
            .execute(&mut *tx)
            .await?;
    }
    sqlx::query("UPDATE jkc_ops.alerts SET fund_code=NULL WHERE id=$1")
        .bind(cursor + 1)
        .execute(&mut *tx)
        .await?;
    let other = if code == "510005" { "510006" } else { "510005" };
    sqlx::query("INSERT INTO public.fund_info(code,name,market) VALUES($1,'other','SH')")
        .bind(other)
        .execute(&mut *tx)
        .await?;
    sqlx::query("INSERT INTO public.fund_daily(code,trade_date,close,nav,nav_date,premium_rate) VALUES($1,'2026-06-13',1,1,'2026-06-13',0)").bind(other).execute(&mut *tx).await?;
    sqlx::query("REFRESH MATERIALIZED VIEW public.fund_snapshot")
        .execute(&mut *tx)
        .await?;
    for (at, n) in [
        ("2026-06-13 08:29", 0),
        ("2026-06-14 08:32", 0),
        ("2026-06-13 08:32", 1),
        ("2026-06-13 08:33", 0),
    ] {
        let sql = include_str!("../src/evaluate.sql").replace(
            "(now() AT TIME ZONE 'Asia/Shanghai')",
            &format!("timestamp '{at}'"),
        );
        let result: (i64, i64, i64, i64) = sqlx::query_as(&sql)
            .bind(cursor)
            .fetch_one(&mut *tx)
            .await?;
        assert_eq!(result.1, n);
    }
    tx.rollback().await?;
    let rows = call(&app, "GET", "alerts", user, null.clone(), 200).await;
    assert_eq!(rows[0]["matched_code"], code);
    call(&app, "DELETE", &path, user, null, 200).await;
    sqlx::query("DELETE FROM public.fund_daily WHERE code=$1")
        .bind(&code)
        .execute(&db)
        .await?;
    sqlx::query("DELETE FROM public.fund_info WHERE code=$1")
        .bind(&code)
        .execute(&db)
        .await?;
    sqlx::query("REFRESH MATERIALIZED VIEW public.fund_snapshot")
        .execute(&db)
        .await?;
    sqlx::query("DELETE FROM jkc_ops.audit WHERE actor=ANY($1)")
        .bind(&ids)
        .execute(&db)
        .await?;
    sqlx::query("DELETE FROM jkc_identity.sessions WHERE account_id=ANY($1)")
        .bind(&ids)
        .execute(&db)
        .await?;
    sqlx::query("DELETE FROM jkc_identity.accounts WHERE id=ANY($1)")
        .bind(&ids)
        .execute(&db)
        .await?;
    Ok(())
}
