use sqlx::postgres::{PgConnectOptions, PgPoolOptions};
use std::{env, net::SocketAddr, process::ExitCode, time::Duration};

fn setting(name: &str) -> Result<Option<String>, &'static str> {
    match env::var(name) {
        Ok(value) if !value.trim().is_empty() => Ok(Some(value)),
        Err(env::VarError::NotPresent) => Ok(None),
        _ => Err("invalid environment setting"),
    }
}

async fn run() -> Result<(), &'static str> {
    let addr: SocketAddr = setting("JKC_BIND")?
        .as_deref()
        .unwrap_or("127.0.0.1:8080")
        .parse()
        .map_err(|_| "invalid JKC_BIND")?;
    if setting("JKC_ALLOW_REGISTRATION")?.as_deref() == Some("local-test")
        && (!cfg!(debug_assertions) || !addr.ip().is_loopback())
    {
        return Err("local-test requires a loopback debug server");
    }
    let pool = match setting("DATABASE_URL")? {
        Some(url) => {
            if !(url.starts_with("postgres://") || url.starts_with("postgresql://")) {
                return Err("invalid DATABASE_URL");
            }
            let options = url
                .parse::<PgConnectOptions>()
                .map_err(|_| "invalid DATABASE_URL")?;
            Some(
                PgPoolOptions::new()
                    .max_connections(8)
                    .acquire_timeout(Duration::from_secs(3))
                    .connect_lazy_with(options),
            )
        }
        None => None,
    };
    let app =
        jkc_server::configured_router(pool.clone(), setting("JKC_ALLOWED_ORIGINS")?.as_deref())?;
    let listener = tokio::net::TcpListener::bind(addr)
        .await
        .map_err(|_| "bind failed")?;
    eprintln!(
        "jkc-server listening on {}",
        listener.local_addr().map_err(|_| "address unavailable")?
    );
    #[cfg(feature = "operations")]
    if setting("JKC_ALERT_EVALUATION")?.as_deref() == Some("1") {
        let db = pool.clone().ok_or("alert evaluation requires database")?;
        tokio::spawn(async move {
            let mut cursor = 0;
            loop {
                match jkc_operations::evaluate_batch(&db, cursor).await {
                    Ok((next, _)) => cursor = next,
                    Err(_) => eprintln!("alert evaluation unavailable"),
                }
                tokio::time::sleep(Duration::from_secs(60)).await;
            }
        });
    }
    axum::serve(listener, app)
        .with_graceful_shutdown(shutdown())
        .await
        .map_err(|_| "server failed")?;
    if let Some(pool) = pool {
        pool.close().await;
    }
    Ok(())
}

async fn shutdown() {
    #[cfg(unix)]
    {
        use tokio::signal::unix::{signal, SignalKind};
        if let Ok(mut term) = signal(SignalKind::terminate()) {
            tokio::select! {
                _ = term.recv() => {},
                _ = tokio::signal::ctrl_c() => {},
            }
            return;
        }
    }
    let _ = tokio::signal::ctrl_c().await;
}

#[tokio::main]
async fn main() -> ExitCode {
    match run().await {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("{message}");
            ExitCode::FAILURE
        }
    }
}
