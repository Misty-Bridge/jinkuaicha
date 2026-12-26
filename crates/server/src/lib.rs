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
mod capabilities;
mod mode;
pub use mode::Mode;

pub fn router(pool: Option<PgPool>) -> Router {
    configured_router(pool, None).expect("empty origin list")
}

pub fn configured_router(
    pool: Option<PgPool>,
    origins: Option<&str>,
) -> Result<Router, &'static str> {
    mode_router(pool, origins, Mode::parse(None)?)
}

pub fn mode_router(
    pool: Option<PgPool>,
    origins: Option<&str>,
    mode: Mode,
) -> Result<Router, &'static str> {
    let app = Router::new()
        .route("/healthz", get(|| async { Json(json!({"status":"ok"})) }))
        .route("/readyz", get(ready))
        .route("/api/v1/health", get(health))
        .with_state((mode, pool.clone()));
    let app = if matches!(mode.name(), "identity" | "accounts" | "combined") {
        app.route(
            "/api/v1/auth/capabilities",
            get(capabilities::get).with_state((mode, pool.clone())),
        )
    } else {
        app
    };
    let app = match mode {
        #[cfg(feature = "modules")]
        Mode::Modules => app
            .merge(jkc_formula::router(pool.clone()))
            .merge(jkc_operations::modules_router(pool.clone()))
            .merge(
                jkc_identity::configured_router(pool, jkc_identity::Registration::Closed, None)
                    .layer(middleware::from_fn(mode::admin_directory)),
            ),
        #[cfg(feature = "accounts")]
        Mode::Accounts => {
            app.merge(jkc_identity::router(pool).layer(middleware::from_fn(mode::personal)))
        }
        Mode::Identity => app.merge(
            jkc_identity::configured_router(pool, jkc_identity::Registration::Closed, None)
                .layer(middleware::from_fn(mode::limited)),
        ),
        #[cfg(feature = "market")]
        Mode::Market => app.merge(jkc_market::router(pool)),
        #[cfg(feature = "market")]
        Mode::Combined => {
            let app = app
                .merge(jkc_identity::router(pool.clone()))
                .merge(jkc_market::router(pool.clone()));
            #[cfg(feature = "formula")]
            let app = app.merge(jkc_formula::router(pool.clone()));
            #[cfg(feature = "operations")]
            let app = app.merge(jkc_operations::configured_router(
                pool,
                std::env::var("JKC_ALLOW_MV_REFRESH").as_deref() == Ok("1"),
            ));
            app
        }
    };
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

async fn probe(mode: Mode, pool: Option<PgPool>) -> bool {
    match pool {
        Some(db) => mode.ready(&db).await,
        None => false,
    }
}

async fn ready(State((mode, pool)): State<(Mode, Option<PgPool>)>) -> Response {
    if probe(mode, pool).await {
        Json(json!({"status":"ok","service":mode.name()})).into_response()
    } else {
        error(StatusCode::SERVICE_UNAVAILABLE)
    }
}

async fn health(State((mode, pool)): State<(Mode, Option<PgPool>)>) -> Json<serde_json::Value> {
    let valid = probe(mode, pool).await;
    Json(json!({"code":0,"message":"success","data":{
        "status":if valid {"ok"} else {"degraded"},
        "service":mode.name(),
        "timestamp":chrono::Utc::now(),
        "database":if valid {"ok"} else {"error"},
        "redis":"unavailable",
        "latest_data_date":null
    }}))
}
