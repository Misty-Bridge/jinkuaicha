use axum::{
    body::{to_bytes, Body},
    http::Request,
};
use serde_json::Value;
use tower::ServiceExt;

async fn request(method: &str, path: &str, expected: u16) -> Value {
    let response = jkc_server::router(None)
        .oneshot(
            Request::builder()
                .method(method)
                .uri(path)
                .body(Body::empty())
                .unwrap(),
        )
        .await
        .unwrap();
    assert_eq!(response.status(), expected, "{path}");
    assert_eq!(response.headers()["cache-control"], "no-store");
    assert_eq!(response.headers()["x-content-type-options"], "nosniff");
    assert!(!response
        .headers()
        .contains_key("access-control-allow-origin"));
    serde_json::from_slice(&to_bytes(response.into_body(), 4096).await.unwrap()).unwrap()
}

#[tokio::test]
async fn probes_distinguish_liveness_and_readiness() {
    assert_eq!(request("GET", "/healthz", 200).await["status"], "ok");
    assert_eq!(request("GET", "/readyz", 503).await["code"], 503);
    let health = request("GET", "/api/v1/health", 200).await;
    assert_eq!(health["code"], 0);
    assert_eq!(health["data"]["status"], "degraded");
    assert_eq!(health["data"]["database"], "error");
}

#[tokio::test]
async fn disabled_admin_and_invalid_method() {
    assert_eq!(
        request("POST", "/api/v1/admin/exec", 404).await["code"],
        404
    );
    assert_eq!(request("POST", "/healthz", 405).await["code"], 405);
}

#[test]
fn reject_unsafe_or_ambiguous_origins() {
    for origin in [
        "*",
        "null",
        "https://*.example.org",
        "https://example.org/path",
        "http://example.org",
        "https://example.org@elsewhere.example.org",
        "https://example.org,",
    ] {
        assert!(jkc_server::configured_router(None, Some(origin)).is_err());
    }
}

#[tokio::test]
async fn preflight_and_actual_use_exact_origin() {
    let app =
        jkc_server::configured_router(None, Some("https://app.example.org,http://localhost:5173"))
            .unwrap();
    for origin in [
        "https://app.example.org",
        "http://localhost:5173",
        "https://app.example.org.invalid",
    ] {
        for method in ["GET", "OPTIONS"] {
            let req = Request::builder()
                .method(method)
                .uri("/api/v1/health")
                .header("origin", origin)
                .header("access-control-request-method", "PUT")
                .header(
                    "access-control-request-headers",
                    "authorization,content-type",
                )
                .body(Body::empty())
                .unwrap();
            let res = app.clone().oneshot(req).await.unwrap();
            assert!(res.status().is_success());
            let h = res.headers();
            assert_eq!(h["cache-control"], "no-store");
            assert!(h["vary"]
                .to_str()
                .unwrap()
                .to_lowercase()
                .contains("origin"));
            assert!(!h.contains_key("access-control-allow-credentials"));
            if origin.ends_with(".invalid") {
                assert!(!h.contains_key("access-control-allow-origin"));
                continue;
            }
            assert_eq!(h["access-control-allow-origin"], origin);
            if method == "OPTIONS" {
                for verb in ["GET", "POST", "PUT", "DELETE"] {
                    assert!(h["access-control-allow-methods"]
                        .to_str()
                        .unwrap()
                        .contains(verb));
                }
                for header in ["authorization", "content-type"] {
                    assert!(h["access-control-allow-headers"]
                        .to_str()
                        .unwrap()
                        .contains(header));
                }
            }
        }
    }
}

#[tokio::test]
#[cfg(feature = "market")]
async fn modules_are_mounted_without_test_fixtures() {
    assert_eq!(request("GET", "/api/v1/funds", 503).await["code"], 503);
    assert_eq!(
        request("GET", "/api/v1/funds/599991", 503).await["code"],
        503
    );
    let res = jkc_server::router(None)
        .oneshot(
            Request::builder()
                .uri("/api/v1/auth/me")
                .body(Body::empty())
                .unwrap(),
        )
        .await
        .unwrap();
    assert!(matches!(res.status().as_u16(), 401 | 503));
}

#[tokio::test]
#[ignore = "requires a private loopback jkc_server database on port 55432"]
#[cfg(feature = "market")]
async fn local_database_and_both_modules() {
    use sqlx::postgres::{PgConnectOptions, PgPoolOptions, PgSslMode};
    let opts = PgConnectOptions::new_without_pgpass()
        .host("127.0.0.1")
        .port(55432)
        .username("postgres")
        .database("jkc_server")
        .ssl_mode(PgSslMode::Disable);
    let pool = PgPoolOptions::new()
        .max_connections(2)
        .connect_with(opts)
        .await
        .unwrap();
    let app = jkc_server::router(Some(pool.clone()));
    for (path, expected) in [
        ("/readyz", 200),
        ("/api/v1/health", 200),
        ("/api/v1/funds?page=1&size=50", 200),
        ("/api/v1/auth/me", 401),
    ] {
        let res = app
            .clone()
            .oneshot(Request::builder().uri(path).body(Body::empty()).unwrap())
            .await
            .unwrap();
        assert_eq!(res.status().as_u16(), expected, "{path}");
        let json: Value =
            serde_json::from_slice(&to_bytes(res.into_body(), 1_048_576).await.unwrap()).unwrap();
        if path.ends_with("/health") {
            assert_eq!(json["data"]["database"], "ok");
        }
        if path.contains("/funds") {
            assert!(json["data"].is_array());
        }
    }
    pool.close().await;
}

#[tokio::test]
async fn isolated_modes_exclude_other_domains() {
    use jkc_server::{mode_router, Mode};
    let app = mode_router(None, None, Mode::Identity).unwrap();
    for (method, path, status) in [
        ("GET", "/api/v1/funds", 404),
        ("GET", "/api/v1/admin/users", 404),
        ("POST", "/api/v1/auth/register", 404),
        ("POST", "/api/v1/auth/close", 404),
        ("PATCH", "/api/v1/auth/me", 404),
        ("POST", "/api/v1/auth/recover", 404),
        ("GET", "/api/v1/auth/avatar", 404),
        ("GET", "/api/v1/formulas", 404),
        ("GET", "/api/v1/alerts", 404),
        ("GET", "/api/v1/admin/monitor", 404),
        ("GET", "/api/v1/auth/me", 503),
        ("POST", "/api/v1/auth/login", 503),
        ("GET", "/api/v1/settings", 503),
        ("GET", "/api/v1/watchlist", 503),
    ] {
        let response = app
            .clone()
            .oneshot(
                Request::builder()
                    .method(method)
                    .uri(path)
                    .body(Body::empty())
                    .unwrap(),
            )
            .await
            .unwrap();
        assert_eq!(response.status().as_u16(), status, "{method} {path}");
    }
    #[cfg(feature = "market")]
    {
        let app = mode_router(None, None, Mode::Market).unwrap();
        for path in [
            "auth/me",
            "admin/monitor",
            "admin/users",
            "formulas",
            "alerts",
            "settings",
            "watchlist",
        ] {
            let res = app
                .clone()
                .oneshot(
                    Request::builder()
                        .uri(format!("/api/v1/{path}"))
                        .body(Body::empty())
                        .unwrap(),
                )
                .await
                .unwrap();
            assert_eq!(res.status(), 404, "{path}");
        }
    }
    #[cfg(not(feature = "market"))]
    {
        assert_eq!(Mode::parse(None).unwrap(), Mode::Identity);
        assert!(Mode::parse(Some("combined")).is_err());
        assert!(Mode::parse(Some("market")).is_err());
    }
    assert!(Mode::parse(Some("typo")).is_err());
}
