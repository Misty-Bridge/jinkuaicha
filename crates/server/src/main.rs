use jkc_server::Mode;
use std::{env, net::SocketAddr, process::ExitCode};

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
    let mode = Mode::parse(setting("JKC_SERVICE_MODE")?.as_deref())?;
    let registration = setting("JKC_ALLOW_REGISTRATION")?;
    let registration_allowed = mode.accounts() && registration.as_deref() == Some("1");
    #[cfg_attr(not(feature = "operations"), allow(unused_variables))]
    let evaluate = match setting("JKC_ALERT_EVALUATION")?.as_deref() {
        None | Some("0") => false,
        Some("1") if cfg!(feature = "operations") && !mode.isolated() => true,
        Some("projection") if cfg!(feature = "operations") && mode.name() == "modules" => true,
        _ => return Err("invalid alert evaluation mode"),
    };
    if mode.isolated()
        && (!addr.ip().is_loopback()
            || (!registration_allowed && !matches!(registration.as_deref(), None | Some("0")))
            || setting("JKC_ALLOW_MV_REFRESH")?.as_deref() == Some("1"))
    {
        return Err("isolated modes require loopback and disabled writes outside their scope");
    }
    let pool = setting("DATABASE_URL")?
        .map(|url| mode.pool(&url))
        .transpose()?;
    let app = jkc_server::mode_router(
        pool.clone(),
        setting("JKC_ALLOWED_ORIGINS")?.as_deref(),
        mode,
    )?;
    let listener = tokio::net::TcpListener::bind(addr)
        .await
        .map_err(|_| "bind failed")?;
    eprintln!(
        "jkc-server listening on {}",
        listener.local_addr().map_err(|_| "address unavailable")?
    );
    #[cfg(feature = "operations")]
    if evaluate {
        let db = pool.clone().ok_or("alert evaluation requires database")?;
        tokio::spawn(async move {
            let mut cursor = 0;
            loop {
                if mode.isolated() && !mode.ready(&db).await {
                    eprintln!("alert projection not ready");
                    tokio::time::sleep(std::time::Duration::from_secs(60)).await;
                    continue;
                }
                match jkc_operations::evaluate_page(&db, cursor, mode.name() == "modules").await {
                    Ok(page) => {
                        cursor = page.cursor;
                        if page.missing > 0 {
                            eprintln!("alert rules without usable data: {}", page.missing);
                        }
                        if cursor != 0 {
                            tokio::time::sleep(std::time::Duration::from_millis(200)).await;
                            continue;
                        }
                    }
                    Err(_) => eprintln!("alert evaluation unavailable"),
                }
                tokio::time::sleep(std::time::Duration::from_secs(60)).await;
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

#[tokio::main(worker_threads = 2)]
async fn main() -> ExitCode {
    match run().await {
        Ok(()) => ExitCode::SUCCESS,
        Err(message) => {
            eprintln!("{message}");
            ExitCode::FAILURE
        }
    }
}
