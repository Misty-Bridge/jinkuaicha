use jkc_identity::migration::{transfer, Inventory};
use sqlx::PgPool;
use std::process::ExitCode;

async fn verify() -> Result<(), ()> {
    let mut args = std::env::args().skip(1);
    let port = args.next().ok_or(())?.parse::<u16>().map_err(|_| ())?;
    let user = args.next().ok_or(())?;
    if !user.starts_with("qa_")
        || user.len() != 35
        || !user[3..].bytes().all(|b| b.is_ascii_hexdigit())
    {
        return Err(());
    }
    let connect = |name: &str| format!("postgres://{user}@127.0.0.1:{port}/{name}?sslmode=disable");
    let src = PgPool::connect(&connect("legacy")).await.map_err(|_| ())?;
    let dst = PgPool::connect(&connect("qa")).await.map_err(|_| ())?;
    let counts = Inventory {
        users: 29,
        verified: 23,
        favorites: 97,
        owners: 8,
        settings: 0,
    };
    let mode = args.next().ok_or(())?;
    let r = transfer(&src, &dst, counts, mode != "dry").await;
    match (mode.as_str(), r) {
        ("dry" | "apply", Ok(29)) | ("repeat", Ok(0)) | ("conflict", Err(_)) => Ok(()),
        _ => Err(()),
    }
}

#[tokio::main]
async fn main() -> ExitCode {
    std::panic::set_hook(Box::new(|_| {}));
    match verify().await {
        Ok(()) => ExitCode::SUCCESS,
        Err(()) => ExitCode::FAILURE,
    }
}
