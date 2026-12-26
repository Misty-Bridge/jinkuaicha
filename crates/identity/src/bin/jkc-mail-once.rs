//! One explicit batch per invocation. No timer, no credentials in the CLI.
use chrono::{DateTime, Utc};
use jkc_identity::{
    cloud::{dispatch_batch, LocalSdk},
    Purpose,
};
use sqlx::{
    postgres::{PgConnectOptions, PgPoolOptions, PgSslMode},
    ConnectOptions, PgPool,
};
use std::{env, process::ExitCode};

#[derive(Clone, Copy)]
enum Mode {
    Check,
    Send(Purpose),
}
fn mode(args: &[String], allow: Option<&str>) -> Result<Mode, ()> {
    match (args, allow) {
        ([flag], Some("check")) if flag == "--check" => Ok(Mode::Check),
        ([flag, kind], Some("verify")) if flag == "--send" && kind == "verify" => {
            Ok(Mode::Send(Purpose::Enrollment))
        }
        ([flag, kind], Some("reset")) if flag == "--send" && kind == "reset" => {
            Ok(Mode::Send(Purpose::Recovery))
        }
        _ => Err(()),
    }
}

#[cfg(target_os = "linux")]
fn protected() -> bool {
    use std::os::{
        raw::{c_int, c_ulong},
        unix::fs::{FileTypeExt, MetadataExt},
    };
    unsafe extern "C" {
        fn prctl(option: c_int, ...) -> c_int;
    }
    // SAFETY: Linux PR_SET_DUMPABLE(0) / PR_GET_DUMPABLE, no pointer arguments.
    let call = |op| unsafe { prctl(op, 0 as c_ulong, 0 as c_ulong, 0 as c_ulong, 0 as c_ulong) };
    if call(4) != 0 || call(3) != 0 {
        return false;
    }
    let Ok(dir) = std::fs::symlink_metadata("/run/jkc-identity") else {
        return false;
    };
    let Ok(sock) = std::fs::symlink_metadata("/run/jkc-identity/.s.PGSQL.55439") else {
        return false;
    };
    dir.is_dir()
        && dir.mode() & 0o027 == 0
        && sock.file_type().is_socket()
        && (dir.uid() == 0 || dir.uid() == sock.uid())
}
#[cfg(not(target_os = "linux"))]
fn protected() -> bool {
    false
}

const RIGHTS: &str = r#"SELECT current_user='jkc_mail' AND current_user=session_user
 AND current_database()='jkc_identity' AND current_setting('port')='55439'
 AND inet_client_addr() IS NULL AND inet_server_addr() IS NULL
 AND NOT (rolsuper OR rolinherit OR rolcreatedb OR rolcreaterole OR rolreplication OR rolbypassrls)
 AND NOT has_database_privilege(current_database(),'CREATE')
 AND NOT has_schema_privilege('jkc_identity','CREATE')
 AND NOT EXISTS (SELECT FROM pg_auth_members WHERE member=pg_roles.oid)
 AND NOT EXISTS (
   SELECT FROM pg_class t JOIN pg_namespace n ON t.relnamespace=n.oid
   WHERE n.nspname='jkc_identity' AND t.relkind IN ('r','p','v','m','f') AND (
   pg_has_role(t.relowner,'USAGE') OR has_table_privilege(t.oid,'DELETE,TRUNCATE,TRIGGER')
   OR has_any_column_privilege(t.oid,'INSERT,REFERENCES')
   OR EXISTS(SELECT FROM pg_attribute c WHERE c.attrelid=t.oid AND c.attnum>0 AND NOT c.attisdropped
    AND (has_column_privilege(t.oid,c.attnum,'SELECT') IS DISTINCT FROM
        (t.relname IN ('enrollment','recovery') OR (t.relname='accounts' AND c.attname IN ('id','email','state')))
     OR has_column_privilege(t.oid,c.attnum,'UPDATE') IS DISTINCT FROM
        (t.relname IN ('enrollment','recovery') AND c.attname IN ('digest','expires_at','attempts','next_attempt')))))
 )
 AND NOT EXISTS(SELECT FROM (VALUES ('enrollment'),('recovery')) t(tab)
 CROSS JOIN (VALUES ('digest'),('expires_at'),('attempts'),('next_attempt')) a(col)
 WHERE NOT has_column_privilege('jkc_identity.'||tab,col,'UPDATE'))
 FROM pg_roles WHERE rolname=current_user"#;

async fn db() -> Result<PgPool, ()> {
    if env::vars_os().any(|(k, _)| k.to_string_lossy().starts_with("PG")) {
        return Err(());
    }
    let opts = PgConnectOptions::new_without_pgpass()
        .socket("/run/jkc-identity")
        .port(55439)
        .database("jkc_identity")
        .username("jkc_mail")
        .ssl_mode(PgSslMode::Disable)
        .disable_statement_logging();
    PgPoolOptions::new()
        .max_connections(1)
        .after_connect(|c, _| {
            Box::pin(async move {
                if !sqlx::query_scalar::<_, bool>(RIGHTS)
                    .fetch_one(&mut *c)
                    .await?
                {
                    return Err(sqlx::Error::Protocol("unexpected queue permissions".into()));
                }
                sqlx::query("SET statement_timeout='5s'")
                    .execute(&mut *c)
                    .await?;
                Ok(())
            })
        })
        .connect_with(opts)
        .await
        .map_err(|_| ())
}
fn cutoff(s: &str, now: DateTime<Utc>) -> Result<DateTime<Utc>, ()> {
    let start = DateTime::parse_from_rfc3339(s).map_err(|_| ())?.to_utc();
    if start > now || start < now - chrono::Duration::minutes(30) {
        return Err(());
    }
    Ok(start)
}
async fn execute(run: Mode) -> Result<(), ()> {
    let sdk = LocalSdk::for_mail().await.map_err(|_| ())?;
    let pool = db().await?;
    match run {
        Mode::Check => println!("queue_ready=true sent=0"),
        Mode::Send(kind) => {
            let now: DateTime<Utc> = sqlx::query_scalar("SELECT now()")
                .fetch_one(&pool)
                .await
                .map_err(|_| ())?;
            let start = cutoff(&env::var("JKC_MAIL_SINCE").map_err(|_| ())?, now)?;
            let summary = dispatch_batch(&pool, &sdk, kind, start)
                .await
                .map_err(|_| ())?;
            println!("sent={} failed={}", summary.sent, summary.failed);
            if summary.failed != 0 {
                return Err(());
            }
        }
    }
    Ok(())
}
fn main() -> ExitCode {
    std::panic::set_hook(Box::new(|_| eprintln!("mail batch stopped")));
    if protected() {
        if let Ok(run) = mode(
            &env::args().skip(1).collect::<Vec<_>>(),
            env::var("JKC_MAIL_ONCE").ok().as_deref(),
        ) {
            if let Ok(runtime) = tokio::runtime::Builder::new_current_thread()
                .enable_all()
                .build()
            {
                if runtime.block_on(execute(run)).is_ok() {
                    return ExitCode::SUCCESS;
                }
            }
        }
    }
    eprintln!("mail batch disabled or unavailable; no automatic retry");
    ExitCode::FAILURE
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn explicit_purpose_and_fresh_window() {
        let args = ["--send".into(), "reset".into()];
        assert!(mode(&args, None).is_err());
        assert!(mode(&args, Some("verify")).is_err());
        assert!(mode(&args, Some("reset")).is_ok());
        assert!(mode(&["--check".into()], Some("check")).is_ok());
        let now = Utc::now();
        assert!(cutoff(&now.to_rfc3339(), now).is_ok());
        for minutes in [-31, 1] {
            assert!(cutoff(
                &(now + chrono::Duration::minutes(minutes)).to_rfc3339(),
                now
            )
            .is_err());
        }
    }
}
