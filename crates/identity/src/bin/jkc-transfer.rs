//! One-shot operator binary only. No service routes, redirects, proxies or row logging.
use jkc_identity::migration::{transfer, Bundle, Inventory, SOURCE_SQL};
use reqwest::{
    header::{HeaderValue, AUTHORIZATION, CONTENT_TYPE},
    redirect::Policy,
    Client,
};
use sqlx::{
    postgres::{PgConnectOptions, PgPoolOptions, PgSslMode},
    ConnectOptions, PgPool,
};
use std::{
    env,
    io::{self, IsTerminal, Read},
    process::ExitCode,
    time::Duration,
};
use zeroize::Zeroizing;

const DIR: &str = "/run/jkc-identity";
const MAX: usize = 4 * 1024 * 1024;

fn remote(opts: PgConnectOptions) -> Result<PgConnectOptions, ()> {
    if opts.get_socket().is_some() || opts.get_host().starts_with('/') || opts.get_host().is_empty()
    {
        return Err(());
    }
    Ok(opts.ssl_mode(PgSslMode::VerifyFull))
}
fn local() -> PgConnectOptions {
    PgConnectOptions::new_without_pgpass()
        .socket(DIR)
        .port(55439)
        .database("jkc_identity")
        .username("jkc_migrate")
        .ssl_mode(PgSslMode::Disable)
}

#[cfg(unix)]
fn socket_allowed() -> bool {
    use std::os::unix::fs::{FileTypeExt, MetadataExt};
    let Ok(dir) = std::fs::symlink_metadata(DIR) else {
        return false;
    };
    let Ok(socket) = std::fs::symlink_metadata(format!("{DIR}/.s.PGSQL.55439")) else {
        return false;
    };
    dir.is_dir()
        && dir.mode() & 0o027 == 0
        && socket.file_type().is_socket()
        && (dir.uid() == 0 || dir.uid() == socket.uid())
}
#[cfg(not(unix))]
fn socket_allowed() -> bool {
    false
}

async fn pool(name: &str) -> Result<PgPool, ()> {
    let input = Zeroizing::new(env::var(name).map_err(|_| ())?);
    let peer = name == "JKC_TRANSFER_TARGET" && input.as_str() == "local-peer";
    let opts = if peer {
        if !socket_allowed() || env::vars_os().any(|(k, _)| k.to_string_lossy().starts_with("PG")) {
            return Err(());
        }
        local()
    } else {
        remote(input.parse::<PgConnectOptions>().map_err(|_| ())?)?
    };
    let pool = PgPoolOptions::new()
        .max_connections(1)
        .connect_with(opts.disable_statement_logging())
        .await
        .map_err(|_| ())?;
    if peer {
        let ok:bool=sqlx::query_scalar("SELECT inet_server_addr() IS NULL AND inet_client_addr() IS NULL AND session_user='jkc_migrate' AND current_user=session_user AND current_database()='jkc_identity' AND current_setting('port')='55439'").fetch_one(&pool).await.map_err(|_|())?;
        if !ok {
            return Err(());
        }
    }
    Ok(pool)
}

#[cfg(any(unix, test))]
fn endpoint(project: &str) -> Result<String, ()> {
    if project.len() != 20
        || !project
            .bytes()
            .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit())
    {
        return Err(());
    }
    Ok(format!(
        "https://api.supabase.com/v1/projects/{project}/database/query/read-only"
    ))
}
#[cfg(unix)]
fn pinned() -> Result<String, ()> {
    use std::os::unix::fs::MetadataExt;
    // Owned by root outside the application and the migration user's control.
    let path = "/etc/jkc-transfer.project";
    let f = std::fs::symlink_metadata(path).map_err(|_| ())?;
    if !f.is_file() || f.uid() != 0 || f.mode() & 0o022 != 0 || f.len() > 22 {
        return Err(());
    }
    endpoint(std::fs::read_to_string(path).map_err(|_| ())?.trim())
}
#[cfg(not(unix))]
fn pinned() -> Result<String, ()> {
    Err(())
}

fn authorization() -> Result<HeaderValue, ()> {
    let stdin = io::stdin();
    if stdin.is_terminal() {
        return Err(());
    }
    #[cfg(unix)]
    {
        use std::os::unix::fs::FileTypeExt;
        if !std::fs::metadata("/proc/self/fd/0")
            .map_err(|_| ())?
            .file_type()
            .is_fifo()
        {
            return Err(());
        }
    }
    let mut value = Zeroizing::new(String::from("Bearer "));
    stdin
        .lock()
        .take(8193)
        .read_to_string(&mut value)
        .map_err(|_| ())?;
    let s = value.trim_end_matches(['\r', '\n']);
    if value.len() > 8199 || s.len() <= 7 || s[7..].bytes().any(|b| !b.is_ascii_graphic()) {
        return Err(());
    }
    let mut header = HeaderValue::from_str(s).map_err(|_| ())?;
    header.set_sensitive(true);
    Ok(header)
}

#[derive(serde::Deserialize)]
#[serde(deny_unknown_fields)]
struct Row {
    bundle: Bundle,
}

fn parse(body: &[u8]) -> Result<Bundle, ()> {
    if body.len() > MAX {
        return Err(());
    }
    let [row]: [Row; 1] = serde_json::from_slice(body).map_err(|_| ())?;
    Ok(row.bundle)
}

#[derive(Clone, Copy)]
enum Projection {
    Counts,
    Rows,
}
const TOTALS: &str = "SELECT
 (SELECT count(*) FROM auth.users) AS users,
 (SELECT count(*) FROM auth.users WHERE email_confirmed_at IS NOT NULL) AS verified,
 (SELECT count(*) FROM public.profiles) AS profiles,
 (SELECT count(*) FROM public.fund_favorites) AS favorites,
 (SELECT count(DISTINCT user_id) FROM public.fund_favorites) AS owners,
 (SELECT count(*) FROM public.user_settings) AS settings,
 (SELECT count(*) FROM auth.mfa_factors) AS mfa";

#[derive(serde::Deserialize, serde::Serialize, sqlx::FromRow)]
#[serde(deny_unknown_fields)]
struct Totals {
    users: i64,
    verified: i64,
    profiles: i64,
    favorites: i64,
    owners: i64,
    settings: i64,
    mfa: i64,
}

async fn counts(pool: &PgPool) -> Result<Totals, ()> {
    let mut tx = pool.begin().await.map_err(|_| ())?;
    sqlx::query("SET TRANSACTION READ ONLY")
        .execute(&mut *tx)
        .await
        .map_err(|_| ())?;
    let totals = sqlx::query_as(TOTALS)
        .fetch_one(&mut *tx)
        .await
        .map_err(|_| ())?;
    tx.rollback().await.map_err(|_| ())?;
    Ok(totals)
}
async fn target_counts(db: &PgPool) -> Result<(i64, i64, i64, i64), ()> {
    let mut tx = db.begin().await.map_err(|_| ())?;
    sqlx::query("SET TRANSACTION READ ONLY")
        .execute(&mut *tx)
        .await
        .map_err(|_| ())?;
    let numbers = sqlx::query_as(
        "SELECT
 (SELECT count(*) FROM jkc_identity.accounts),
 (SELECT count(*) FROM jkc_identity.legacy),
 (SELECT count(*) FROM jkc_identity.watchlist),
 (SELECT count(*) FROM jkc_identity.settings)",
    )
    .fetch_one(&mut *tx)
    .await
    .map_err(|_| ())?;
    tx.rollback().await.map_err(|_| ())?;
    Ok(numbers)
}
async fn inventory() -> Result<(), ()> {
    let dst = pool("JKC_TRANSFER_TARGET").await?;
    let (users, legacy, favorites, settings) = target_counts(&dst).await?;
    let src = if env::var("JKC_TRANSFER_SOURCE").as_deref() == Ok("supabase-read-only") {
        decode_counts(readonly(Projection::Counts).await?).await?
    } else {
        counts(&pool("JKC_TRANSFER_SOURCE").await?).await?
    };
    println!(
        "{}",
        serde_json::json!({"source":src,"target":{"users":users,"legacy":legacy,"favorites":favorites,"settings":settings}})
    );
    Ok(())
}
async fn readonly(projection: Projection) -> Result<reqwest::Response, ()> {
    let url = pinned()?;
    let client = Client::builder()
        .https_only(true)
        .no_proxy()
        .redirect(Policy::none())
        .retry(reqwest::retry::never())
        .connect_timeout(Duration::from_secs(8))
        .timeout(Duration::from_secs(40))
        .build()
        .map_err(|_| ())?;
    let request = build_request(&client, url, authorization()?, projection)?;
    client.execute(request).await.map_err(|_| ())
}
fn build_request(
    client: &Client,
    url: String,
    authorization: HeaderValue,
    projection: Projection,
) -> Result<reqwest::Request, ()> {
    let query = match projection {
        Projection::Counts => TOTALS,
        Projection::Rows => SOURCE_SQL,
    };
    client
        .post(url)
        .header(AUTHORIZATION, authorization)
        .header(CONTENT_TYPE, "application/json")
        .header("cache-control", "no-store")
        .body(serde_json::json!({"query":query}).to_string())
        .build()
        .map_err(|_| ())
}
async fn bounded(mut response: reqwest::Response, limit: usize) -> Result<Zeroizing<Vec<u8>>, ()> {
    if !response.status().is_success()
        || response.content_length().is_some_and(|n| n > limit as u64)
    {
        return Err(());
    }
    let mut bytes = Zeroizing::new(Vec::new());
    while let Some(chunk) = response.chunk().await.map_err(|_| ())? {
        if bytes.len() + chunk.len() > limit {
            return Err(());
        }
        bytes.extend_from_slice(&chunk);
    }
    Ok(bytes)
}
async fn decode_counts(response: reqwest::Response) -> Result<Totals, ()> {
    let [values]: [Totals; 1] =
        serde_json::from_slice(&bounded(response, 1024).await?).map_err(|_| ())?;
    Ok(values)
}
async fn decode(response: reqwest::Response) -> Result<Bundle, ()> {
    parse(&bounded(response, MAX).await?)
}

async fn run() -> Result<(), ()> {
    let mut args = env::args().skip(1);
    let commit = match args.next().as_deref() {
        Some("inventory") if args.next().is_none() => return inventory().await,
        Some("apply") => true,
        Some("check") => false,
        _ => return Err(()),
    };
    let mut count = || args.next().ok_or(())?.parse::<i64>().map_err(|_| ());
    let expected = Inventory {
        users: count()?,
        verified: count()?,
        favorites: count()?,
        owners: count()?,
        settings: count()?,
    };
    if args.next().is_some()
        || expected.users <= 0
        || expected.verified > expected.users
        || expected.owners > expected.users
        || expected.settings > expected.users
        || [
            expected.verified,
            expected.owners,
            expected.favorites,
            expected.settings,
        ]
        .iter()
        .any(|n| *n < 0)
    {
        return Err(());
    }
    let dst = pool("JKC_TRANSFER_TARGET").await?;
    let added = if env::var("JKC_TRANSFER_SOURCE").as_deref() == Ok("supabase-read-only") {
        decode(readonly(Projection::Rows).await?)
            .await?
            .import(&dst, expected, commit)
            .await
            .map_err(|_| ())?
    } else {
        let src = pool("JKC_TRANSFER_SOURCE").await?;
        transfer(&src, &dst, expected, commit)
            .await
            .map_err(|_| ())?
    };
    println!(
        "committed={commit} matched={} new={added} unchanged={}",
        expected.users,
        expected.users - added
    );
    Ok(())
}
// Linux UAPI <linux/prctl.h>. Fixed-width long arguments, no pointers.
#[cfg(any(target_os = "linux", test))]
fn disable_and_check(mut call: impl FnMut(i32) -> i32) -> bool {
    const PR_SET_DUMPABLE: i32 = 4;
    const PR_GET_DUMPABLE: i32 = 3;
    call(PR_SET_DUMPABLE) == 0 && call(PR_GET_DUMPABLE) == 0
}
#[cfg(target_os = "linux")]
fn protect_process() -> bool {
    use std::os::raw::{c_int, c_ulong};
    unsafe extern "C" {
        fn prctl(option: c_int, ...) -> c_int;
    }
    // SAFETY: only PR_SET_DUMPABLE(0) and PR_GET_DUMPABLE. All unused
    // variadic arguments are explicitly zeroed at native word width.
    disable_and_check(|option| unsafe {
        prctl(
            option,
            0 as c_ulong,
            0 as c_ulong,
            0 as c_ulong,
            0 as c_ulong,
        )
    })
}
#[cfg(not(target_os = "linux"))]
fn protect_process() -> bool {
    false
}

fn main() -> ExitCode {
    // Must run before Tokio, argument/config parsing, stdin and any database I/O.
    if !protect_process() {
        eprintln!("Transfer refused: process dump protection unavailable.");
        return ExitCode::FAILURE;
    }
    if env::args_os()
        .skip(1)
        .eq([std::ffi::OsString::from("protection-check")])
    {
        println!("process_dumpable=0");
        return ExitCode::SUCCESS;
    }
    protected_main()
}
#[tokio::main(flavor = "current_thread")]
async fn protected_main() -> ExitCode {
    std::panic::set_hook(Box::new(|_| eprintln!("Transfer interrupted")));
    match run().await {
        Ok(()) => ExitCode::SUCCESS,
        Err(()) => {
            eprintln!("Transfer stopped. Check mode, source permissions, target transport, inventory and conflicts. Reconcile before retry.");
            ExitCode::FAILURE
        }
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn dump_protection_fails_closed() {
        for (set, get, expected) in [
            (-1, 0, false),
            (1, 0, false),
            (0, -1, false),
            (0, 1, false),
            (0, 2, false),
            (0, 0, true),
        ] {
            let mut ops = Vec::new();
            let allowed = disable_and_check(|op| {
                ops.push(op);
                match op {
                    4 => set,
                    3 => get,
                    _ => -1,
                }
            });
            assert_eq!(allowed, expected);
            assert_eq!(ops, if set == 0 { vec![4, 3] } else { vec![4] });
        }
    }
    #[cfg(target_os = "linux")]
    #[test]
    fn linux_kernel_confirms_non_dumpable() {
        assert!(protect_process());
    }
    #[test]
    fn only_fixed_socket_can_disable_tls() {
        let opts = local();
        assert_eq!(opts.get_socket().unwrap().to_str(), Some(DIR));
        assert_eq!(opts.get_port(), 55439);
        assert_eq!(opts.get_username(), "jkc_migrate");
        assert_eq!(opts.get_database(), Some("jkc_identity"));
        assert!(matches!(opts.get_ssl_mode(), PgSslMode::Disable));
        assert!(remote(opts).is_err());
        let tcp = PgConnectOptions::new_without_pgpass()
            .host("localhost")
            .ssl_mode(PgSslMode::Disable);
        assert!(matches!(
            remote(tcp).unwrap().get_ssl_mode(),
            PgSslMode::VerifyFull
        ));
        assert!(remote(PgConnectOptions::new_without_pgpass().host("/tmp")).is_err());
    }
    #[test]
    fn fixed_endpoint_and_bounded_response() {
        let project = "abcdefghijklmnopqrst";
        let url = endpoint(project).unwrap();
        assert_eq!(
            url,
            "https://api.supabase.com/v1/projects/abcdefghijklmnopqrst/database/query/read-only"
        );
        for s in [
            "",
            "not a project",
            "abcdefghijklmnopqrs/",
            "abcdefghijklmnopqrs?",
            "abcdefghijklmnopqrs.",
        ] {
            assert!(endpoint(s).is_err())
        }
        let bundle = serde_json::json!({"users":0,"profiles":0,"verified":0,"favorites":0,"owners":0,"settings":0,"mfa":0,"rows":[]});
        let row = serde_json::json!({"bundle":bundle});
        assert!(parse(serde_json::json!([row]).to_string().as_bytes()).is_ok());
        assert!(parse(serde_json::json!([row, row]).to_string().as_bytes()).is_err());
        assert!(parse(b"[]").is_err());
        assert!(parse(&vec![0; MAX + 1]).is_err());
    }
}
#[cfg(test)]
mod synthetic {
    use super::*;
    use serde_json::json;
    fn response(status: u16, data: &serde_json::Value) -> reqwest::Response {
        axum::http::Response::builder()
            .status(status)
            .body(data.to_string())
            .unwrap()
            .into()
    }
    fn sample() -> serde_json::Value {
        let id = uuid::Uuid::new_v4();
        let hash = bcrypt::hash(uuid::Uuid::new_v4().to_string(), 4).unwrap();
        json!([{"bundle":{"users":1,"verified":1,"profiles":1,"favorites":1,"owners":1,"settings":0,"mfa":0,
 "rows":[{"profile":{"id":id,"email":format!("{id}@example.invalid"),"nickname":"","role":"user","status":"active",
 "avatar_ref":null,"last_login":null,"created_at":null,"settings":null,"fund_favorites":[{"fund_code":"000001","added_at":null}],"user_watchlist":[]},"confirmed":true,"credential":hash}]}}])
    }
    #[tokio::test]
    async fn api_contract_without_network() {
        let request = build_request(
            &Client::new(),
            endpoint("abcdefghijklmnopqrst").unwrap(),
            HeaderValue::from_static(""),
            Projection::Rows,
        )
        .unwrap();
        assert_eq!(request.method(), reqwest::Method::POST);
        assert!(request.headers().contains_key(AUTHORIZATION));
        let input: serde_json::Value =
            serde_json::from_slice(request.body().unwrap().as_bytes().unwrap()).unwrap();
        assert!(input == json!({"query":SOURCE_SQL}));
        let aggregate = build_request(
            &Client::new(),
            endpoint("abcdefghijklmnopqrst").unwrap(),
            HeaderValue::from_static(""),
            Projection::Counts,
        )
        .unwrap();
        let q: serde_json::Value =
            serde_json::from_slice(aggregate.body().unwrap().as_bytes().unwrap()).unwrap();
        assert!(q == json!({"query":TOTALS}));
        assert!(!TOTALS.contains("encrypted_password"));
        let raw = json!([{"users":1,"profiles":1,"verified":1,"favorites":1,"owners":1,"settings":0,"mfa":0}]);
        assert!(decode_counts(response(201, &raw)).await.is_ok());
        let mut data = sample();
        assert!(decode_counts(response(201, &data)).await.is_err());
        assert!(decode(response(201, &data)).await.is_ok());
        for status in [301, 307, 401, 403, 429, 500] {
            assert!(decode(response(status, &data)).await.is_err());
        }
        data[0]["bundle"]["rows"][0]["profile"]
            .as_object_mut()
            .unwrap()
            .remove("settings");
        assert!(decode(response(201, &data)).await.is_err());
        let mut extra = sample();
        extra[0]["bundle"]["rows"][0]["unexpected"] = json!(true);
        assert!(decode(response(201, &extra)).await.is_err());
    }
    #[cfg(target_os = "linux")]
    #[tokio::test]
    #[ignore = "private mount namespace with standalone synthetic peer fixture only"]
    async fn peer_management_snapshot() {
        assert_eq!(env::var("JKC_TRANSFER_TARGET").as_deref(), Ok("local-peer"));
        assert!(std::path::Path::new("/run/jkc-identity/isolated-fixture").is_file());
        let db = pool("JKC_TRANSFER_TARGET").await.unwrap();
        let marker: Option<String> =
            sqlx::query_scalar("SELECT current_setting('jkc.synthetic',true)")
                .fetch_one(&db)
                .await
                .unwrap();
        assert_eq!(marker.as_deref(), Some("fixture"));
        assert!(
            sqlx::query("SELECT password_hash FROM jkc_identity.accounts LIMIT 0")
                .execute(&db)
                .await
                .is_err()
        );
        assert!(
            sqlx::query("UPDATE jkc_identity.accounts SET role='admin' WHERE false")
                .execute(&db)
                .await
                .is_err()
        );
        assert!(sqlx::query("SELECT * FROM jkc_identity.sessions LIMIT 0")
            .execute(&db)
            .await
            .is_err());
        let inv = Inventory {
            users: 1,
            verified: 1,
            favorites: 1,
            owners: 1,
            settings: 0,
        };
        assert_eq!(target_counts(&db).await.unwrap(), (0, 0, 0, 0));
        let data = sample();
        let mut incomplete = data.clone();
        incomplete[0]["bundle"]["rows"][0]["profile"]["fund_favorites"] = json!([]);
        assert!(decode(response(201, &incomplete))
            .await
            .unwrap()
            .import(&db, inv, true)
            .await
            .is_err());
        for (apply, n) in [(false, 1), (true, 1), (true, 0)] {
            let result = decode(response(201, &data))
                .await
                .unwrap()
                .import(&db, inv, apply)
                .await
                .unwrap();
            assert_eq!(result, n);
            assert_eq!(
                target_counts(&db).await.unwrap(),
                if apply { (1, 1, 1, 0) } else { (0, 0, 0, 0) }
            );
        }
        assert_eq!(
            sqlx::query_scalar::<_, i64>("SELECT sum(jsonb_array_length(snapshot->'fund_favorites')) FROM jkc_identity.legacy")
                .fetch_one(&db)
                .await
                .unwrap(),
            1
        );
    }
}
