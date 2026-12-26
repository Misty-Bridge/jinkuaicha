use axum::{
    extract::{DefaultBodyLimit, Request, State},
    http::{header, HeaderValue, StatusCode},
    middleware::{self, Next},
    response::{IntoResponse, Response},
    routing::get,
    Json, Router,
};
use serde_json::json;
use sqlx::PgPool;
use std::time::Duration;

pub fn router(pool: Option<PgPool>) -> Router {
    configured_router(pool, None).expect("empty origin list")
}

pub fn configured_router(
    pool: Option<PgPool>,
    origins: Option<&str>,
) -> Result<Router, &'static str> {
    let app = Router::new()
        .route("/healthz", get(|| async { Json(json!({"status":"ok"})) }))
        .route("/readyz", get(ready))
        .route("/api/v1/health", get(health))
        .with_state(pool.clone())
        .merge(jkc_identity::router(pool.clone()))
        .merge(jkc_market::router(pool.clone()));
    #[cfg(feature = "formula")]
    let app = app.merge(jkc_formula::router(pool.clone()));
    #[cfg(feature = "operations")]
    let app = app.merge(jkc_operations::configured_router(
        pool.clone(),
        std::env::var("JKC_ALLOW_MV_REFRESH").as_deref() == Ok("1"),
    ));
    let app = app
        .fallback(|| async { error(StatusCode::NOT_FOUND) })
        .method_not_allowed_fallback(|| async { error(StatusCode::METHOD_NOT_ALLOWED) })
        .layer(DefaultBodyLimit::max(64 * 1024));
    let app = match origins {
        None => app,
        Some(origins) => app.layer(cors(origins)?),
    };
    Ok(app.layer(middleware::from_fn(headers)))
}

fn cors(origins: &str) -> Result<tower_http::cors::CorsLayer, &'static str> {
    use axum::http::Method;
    use tower_http::cors::CorsLayer;
    const INVALID: &str = "invalid JKC_ALLOWED_ORIGINS";
    let mut trusted = Vec::new();
    for raw in origins.split(',').map(str::trim) {
        let url = url::Url::parse(raw).map_err(|_| INVALID)?;
        let local = matches!(url.host_str(), Some("localhost" | "127.0.0.1" | "[::1]"));
        if (url.scheme() != "https" && !(local && url.scheme() == "http"))
            || raw != url.origin().ascii_serialization()
            || raw.contains('*')
        {
            return Err(INVALID);
        }
        trusted.push(HeaderValue::from_str(raw).map_err(|_| INVALID)?);
    }
    Ok(CorsLayer::new()
        .allow_origin(trusted)
        .allow_methods([
            Method::GET,
            Method::HEAD,
            Method::POST,
            Method::PUT,
            Method::PATCH,
            Method::DELETE,
        ])
        .allow_headers([header::AUTHORIZATION, header::CONTENT_TYPE, header::ACCEPT])
        .max_age(Duration::from_secs(300)))
}

fn error(status: StatusCode) -> Response {
    (status, Json(json!({"code":status.as_u16(),"message":status.canonical_reason().unwrap_or("error").to_ascii_lowercase()}))).into_response()
}

async fn headers(req: Request, next: Next) -> Response {
    let mut response = next.run(req).await;
    response
        .headers_mut()
        .insert(header::CACHE_CONTROL, HeaderValue::from_static("no-store"));
    response.headers_mut().insert(
        header::X_CONTENT_TYPE_OPTIONS,
        HeaderValue::from_static("nosniff"),
    );
    response
}

async fn connected(pool: Option<PgPool>) -> bool {
    let Some(pool) = pool else { return false };
    matches!(
        tokio::time::timeout(
            Duration::from_secs(2),
            sqlx::query_scalar::<_, i32>("SELECT 1").fetch_one(&pool)
        )
        .await,
        Ok(Ok(1))
    )
}

async fn ready(State(pool): State<Option<PgPool>>) -> Response {
    if connected(pool).await {
        Json(json!({"status":"ok"})).into_response()
    } else {
        error(StatusCode::SERVICE_UNAVAILABLE)
    }
}

async fn health(State(pool): State<Option<PgPool>>) -> Json<serde_json::Value> {
    let db = connected(pool).await;
    Json(json!({"code":0,"message":"success","data":{
        "status":if db {"ok"} else {"degraded"},
        "timestamp":chrono::Utc::now(),
        "database":if db {"ok"} else {"error"},
        "redis":"unavailable",
        "latest_data_date":null
    }}))
}
