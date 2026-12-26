//! Explicit local bridge only. No cloud authorization material in the Rust service.
use super::*;
use reqwest::{Client, StatusCode as Status};

pub struct LocalSdk(Client);

impl LocalSdk {
    #[cfg(target_os = "linux")]
    pub fn connect() -> Result<Self, Failure> {
        use std::os::unix::fs::{FileTypeExt, MetadataExt};
        const DIR: &str = "/run/jkc-private";
        const PATH: &str = "/run/jkc-private/adapter.sock";
        let dir = std::fs::symlink_metadata(DIR).map_err(|_| OFFLINE)?;
        let sock = std::fs::symlink_metadata(PATH).map_err(|_| OFFLINE)?;
        if !dir.is_dir()
            || dir.mode() & 0o027 != 0
            || !sock.file_type().is_socket()
            || sock.mode() & 0o007 != 0
            || (dir.uid() != 0 && dir.uid() != sock.uid())
        {
            return Err(OFFLINE);
        }
        Client::builder()
            .unix_socket(PATH)
            .no_proxy()
            .redirect(reqwest::redirect::Policy::none())
            .retry(reqwest::retry::never())
            .timeout(std::time::Duration::from_secs(12))
            .build()
            .map(Self)
            .map_err(|_| OFFLINE)
    }
    #[cfg(not(target_os = "linux"))]
    pub fn connect() -> Result<Self, Failure> {
        Err(OFFLINE)
    }
    fn object(owner: Uuid, object: Uuid) -> String {
        format!("http://localhost/avatar/{owner}/{object}")
    }
}
#[async_trait::async_trait]
impl VerificationMail for LocalSdk {
    async fn send(&self, to: &str, kind: Purpose, token: &str) -> Result<(), DeliveryError> {
        let kind = match kind {
            Purpose::Enrollment => "verify",
            Purpose::Recovery => "reset",
        };
        let response = self
            .0
            .post("http://localhost/mail")
            .header("content-type", "application/json")
            .body(json!({"kind":kind,"token":token,"to":to}).to_string())
            .send()
            .await
            .map_err(|_| DeliveryError)?;
        if response.status() != Status::NO_CONTENT {
            return Err(DeliveryError);
        }
        Ok(())
    }
}
#[async_trait::async_trait]
impl PrivateAvatars for LocalSdk {
    async fn put(&self, owner: Uuid, object: Uuid, png: Vec<u8>) -> Result<(), StorageError> {
        let r = self
            .0
            .put(Self::object(owner, object))
            .body(png)
            .send()
            .await
            .map_err(|_| StorageError)?;
        if r.status() != Status::NO_CONTENT {
            return Err(StorageError);
        }
        Ok(())
    }
    async fn get(&self, owner: Uuid, object: Uuid) -> Result<Vec<u8>, StorageError> {
        let mut response = self
            .0
            .get(Self::object(owner, object))
            .send()
            .await
            .map_err(|_| StorageError)?;
        if response.status() != Status::OK {
            return Err(StorageError);
        }
        let mut bytes = Vec::new();
        while let Some(chunk) = response.chunk().await.map_err(|_| StorageError)? {
            if bytes.len() + chunk.len() > 2 * 1024 * 1024 {
                return Err(StorageError);
            }
            bytes.extend_from_slice(&chunk);
        }
        if !bytes.starts_with(b"\x89PNG\r\n\x1a\n") {
            return Err(StorageError);
        }
        Ok(bytes)
    }
}

/// Explicit, bounded dispatch; no timers, background tasks or automatic startup.
/// Only previously requested, unexpired registrations and active accounts qualify.
pub async fn dispatch_pending(
    db: &PgPool,
    mail: &dyn VerificationMail,
    registration: bool,
) -> Result<usize, Failure> {
    let mut sent = 0;
    if registration {
        let addresses:Vec<String>=sqlx::query_scalar("SELECT email FROM jkc_identity.enrollment WHERE digest IS NULL AND attempts<3 AND next_attempt<=now() AND requested_at>now()-interval '30 minutes' ORDER BY requested_at LIMIT 10").fetch_all(db).await?;
        for address in addresses {
            if deliver_enrollment(db, &address, mail).await.is_ok() {
                sent += 1
            }
        }
    }
    let ids:Vec<Uuid>=sqlx::query_scalar("SELECT a.id FROM jkc_identity.recovery r JOIN jkc_identity.accounts a ON r.account_id=a.id WHERE a.state='active' AND r.digest IS NULL AND r.attempts<3 AND r.next_attempt<=now() AND r.requested_at>now()-interval '30 minutes' ORDER BY r.requested_at LIMIT 10").fetch_all(db).await?;
    for id in ids {
        if deliver_recovery(db, id, mail).await.is_ok() {
            sent += 1
        }
    }
    Ok(sent)
}
