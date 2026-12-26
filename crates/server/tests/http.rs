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
