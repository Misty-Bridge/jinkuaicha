use axum::{extract::Request, http::StatusCode, middleware::Next, response::Response};
use sqlx::{
    postgres::{PgConnectOptions, PgPoolOptions},
    ConnectOptions, PgPool,
};
use std::time::Duration;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Mode {
    Identity,
    #[cfg(feature = "modules")]
    Modules,
    #[cfg(feature = "accounts")]
    Accounts,
    #[cfg(feature = "market")]
    Market,
    #[cfg(feature = "market")]
    Combined,
}

impl Mode {
    pub fn parse(value: Option<&str>) -> Result<Self, &'static str> {
        match value {
            #[cfg(feature = "modules")]
            Some("modules") => Ok(Self::Modules),
            #[cfg(feature = "accounts")]
            Some("accounts") => Ok(Self::Accounts),
            Some("identity") => Ok(Self::Identity),
            #[cfg(feature = "market")]
            Some("market") => Ok(Self::Market),
            #[cfg(feature = "market")]
            Some("combined") | None => Ok(Self::Combined),
            #[cfg(not(feature = "market"))]
            None => Ok(Self::Identity),
            _ => Err("unsupported JKC_SERVICE_MODE"),
        }
    }
    pub fn isolated(self) -> bool {
        match self {
            #[cfg(feature = "market")]
            Self::Combined => false,
            _ => true,
        }
    }
    pub fn name(self) -> &'static str {
        match self {
            Self::Identity => "identity",
            #[cfg(feature = "modules")]
            Self::Modules => "modules",
            #[cfg(feature = "accounts")]
            Self::Accounts => "accounts",
            #[cfg(feature = "market")]
            Self::Market => "market",
            #[cfg(feature = "market")]
            Self::Combined => "combined",
        }
    }
    pub fn accounts(self) -> bool {
        #[cfg(feature = "accounts")]
        {
            self == Self::Accounts
        }
        #[cfg(not(feature = "accounts"))]
        {
            false
        }
    }
    fn identity_db(self) -> bool {
        self == Self::Identity || self.accounts()
    }
    fn sql(self) -> &'static str {
        match self {
            #[cfg(feature="accounts")]
            Self::Accounts=>include_str!("accounts-ready.sql"),
            #[cfg(feature="modules")]
            Self::Modules=>include_str!("modules-ready.sql"),
            Self::Identity=>include_str!("identity-ready.sql"),
            #[cfg(feature="market")]
            Self::Market=>include_str!("market-ready.sql"),
            #[cfg(feature="market")]
            Self::Combined=>"SELECT to_regclass('jkc_identity.accounts') IS NOT NULL AND to_regclass('public.fund_snapshot') IS NOT NULL",
        }
    }

    pub fn pool(self, url: &str) -> Result<PgPool, &'static str> {
        if !(url.starts_with("postgres://") || url.starts_with("postgresql://")) {
            return Err("invalid DATABASE_URL");
        }
        let opts = if self.name() == "modules"
            || self.accounts()
            || (self == Self::Identity && !cfg!(debug_assertions))
        {
            let role = if self.name() == "modules" {
                "jkc_modules"
            } else if self.accounts() {
                "jkc_accounts"
            } else {
                "jkc_identity"
            };
            if url
                != format!(
                    "postgresql://{role}@localhost:55439/jkc_identity?host=/run/jkc-identity"
                )
                || std::env::vars_os().any(|(key, _)| key.to_string_lossy().starts_with("PG"))
            {
                return Err("invalid private identity configuration");
            }
            PgConnectOptions::new_without_pgpass()
                .socket("/run/jkc-identity")
                .port(55439)
                .username(role)
                .database("jkc_identity")
                .ssl_mode(sqlx::postgres::PgSslMode::Disable)
        } else {
            let opts = url
                .parse::<PgConnectOptions>()
                .map_err(|_| "invalid DATABASE_URL")?;
            if self == Self::Identity
                && !matches!(opts.get_host(), "localhost" | "127.0.0.1" | "::1")
            {
                return Err("identity debug requires loopback");
            }
            opts
        };
        let pool=PgPoolOptions::new().max_connections(if self.isolated(){2}else{8})
            .acquire_timeout(Duration::from_secs(3))
            .after_connect(move |conn,_|Box::pin(async move {
                if self.isolated() {
                    sqlx::query("SET statement_timeout='4s'").execute(&mut *conn).await?;
                    #[cfg(feature="market")]
                    if self==Mode::Market {
                        sqlx::query("SET search_path=pg_catalog, public").execute(&mut *conn).await?;
                        sqlx::query("SET default_transaction_read_only=on").execute(&mut *conn).await?;
                    }
                    if !sqlx::query_scalar::<_,bool>(self.sql()).fetch_one(&mut *conn).await?{
                        return Err(sqlx::Error::Protocol("invalid service privileges".into()));
                    }
                    if (self.name()=="modules" || self.accounts() || (self==Mode::Identity && !cfg!(debug_assertions))) &&
                        !sqlx::query_scalar::<_,bool>("SELECT inet_server_addr() IS NULL AND inet_client_addr() IS NULL AND current_setting('port')='55439'").fetch_one(conn).await? {
                        return Err(sqlx::Error::Protocol("invalid identity transport".into()));
                    }
                }
                Ok(())
            })).connect_lazy_with(opts.disable_statement_logging());
        Ok(pool)
    }

    pub async fn ready(self, pool: &PgPool) -> bool {
        let check = async {
            let valid = sqlx::query_scalar::<_, bool>(self.sql())
                .fetch_one(pool)
                .await?;
            #[cfg(feature = "market")]
            if self == Self::Market && valid {
                return sqlx::query_scalar::<_,bool>("SELECT EXISTS(SELECT FROM public.fund_snapshot WHERE close>0 AND trade_date <= (now() AT TIME ZONE 'Asia/Shanghai')::date)").fetch_one(pool).await;
            }
            if self.identity_db() && valid {
                return sqlx::query_scalar::<_,bool>("SELECT EXISTS(SELECT FROM jkc_identity.accounts WHERE state='active' AND password_hash IS NOT NULL)").fetch_one(pool).await;
            }
            Ok::<_, sqlx::Error>(valid)
        };
        matches!(
            tokio::time::timeout(Duration::from_secs(2), check).await,
            Ok(Ok(true))
        )
    }
}

pub(super) async fn limited(req: Request, next: Next) -> Response {
    let path = req.uri().path();
    let allowed = match (req.method().as_str(), path) {
        ("POST", "/api/v1/auth/login" | "/api/v1/auth/logout" | "/api/v1/watchlist") => true,
        ("GET" | "HEAD", "/api/v1/auth/me" | "/api/v1/watchlist" | "/api/v1/settings") => true,
        ("PUT", "/api/v1/settings") => true,
        ("DELETE", path) => path
            .strip_prefix("/api/v1/watchlist/")
            .is_some_and(|code| code.len() == 6 && code.bytes().all(|b| b.is_ascii_digit())),
        _ => false,
    };
    if allowed {
        next.run(req).await
    } else {
        super::error(StatusCode::NOT_FOUND)
    }
}

// Only a supervisor may assert that a separately authorized mail worker is healthy.
// The HTTP process has no mail socket, delivery credentials or dispatch privileges.
pub(super) fn authorized_marker(name: &str) -> bool {
    #[cfg(target_os = "linux")]
    {
        use std::os::unix::fs::MetadataExt;
        let valid = |m: &std::fs::Metadata| m.uid() == 0 && m.mode() & 0o022 == 0;
        let Ok(dir) = std::fs::symlink_metadata("/run/jkc-status") else {
            return false;
        };
        let Ok(file) = std::fs::symlink_metadata(format!("/run/jkc-status/{name}")) else {
            return false;
        };
        dir.is_dir()
            && valid(&dir)
            && file.is_file()
            && valid(&file)
            && file
                .modified()
                .ok()
                .and_then(|t| t.elapsed().ok())
                .is_some_and(|age| age < Duration::from_secs(60))
    }
    #[cfg(not(target_os = "linux"))]
    {
        let _ = name;
        false
    }
}

#[cfg(feature = "accounts")]
pub(super) async fn personal(req: Request, next: Next) -> Response {
    let path = req.uri().path();
    match (req.method().as_str(), path) {
        ("POST", "/api/v1/auth/password" | "/api/v1/auth/close")
        | ("PATCH" | "PUT", "/api/v1/auth/me")
        | ("GET" | "PUT" | "HEAD", "/api/v1/auth/avatar") => next.run(req).await,
        (
            "POST",
            "/api/v1/auth/register"
            | "/api/v1/auth/verify"
            | "/api/v1/auth/reset"
            | "/api/v1/auth/recover",
        ) => {
            let signup = matches!(path, "/api/v1/auth/register" | "/api/v1/auth/verify");
            if signup && std::env::var("JKC_ALLOW_REGISTRATION").as_deref() != Ok("1") {
                return super::error(StatusCode::FORBIDDEN);
            }
            if std::env::var("JKC_MAIL_QUEUE").as_deref() != Ok("enabled")
                || (matches!(path, "/api/v1/auth/register" | "/api/v1/auth/recover")
                    && !authorized_marker("mail-ready"))
            {
                return super::error(StatusCode::SERVICE_UNAVAILABLE);
            }
            next.run(req).await
        }
        _ => limited(req, next).await,
    }
}

#[cfg(feature = "modules")]
pub(super) async fn admin_directory(req: Request, next: Next) -> Response {
    if req.method() == axum::http::Method::GET && req.uri().path() == "/api/v1/admin/users" {
        next.run(req).await
    } else {
        super::error(StatusCode::NOT_FOUND)
    }
}
