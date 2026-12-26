//! Explicit local bridge only. No cloud authorization material in the Rust service.
use super::*;
use reqwest::{Client, StatusCode as Status};

pub struct LocalSdk(Client);

impl LocalSdk {
    pub fn connect() -> Result<Self, Failure> {
        Self::restricted(false)
    }
    pub async fn for_mail() -> Result<Self, Failure> {
        let sdk = Self::restricted(true)?;
        let status = sdk
            .0
            .head("http://localhost/ready/mail")
            .send()
            .await
            .map_err(|_| OFFLINE)?
            .status();
        if status != Status::NO_CONTENT {
            return Err(OFFLINE);
        }
        Ok(sdk)
    }
    #[cfg(target_os = "linux")]
    fn restricted(mail: bool) -> Result<Self, Failure> {
        use std::os::unix::fs::{FileTypeExt, MetadataExt};
        let (dir_path, path) = if mail {
            ("/run/jkc-mail", "/run/jkc-mail/adapter.sock")
        } else {
            ("/run/jkc-private", "/run/jkc-private/adapter.sock")
        };
        let dir = std::fs::symlink_metadata(dir_path).map_err(|_| OFFLINE)?;
        let sock = std::fs::symlink_metadata(path).map_err(|_| OFFLINE)?;
        if !dir.is_dir()
            || dir.mode() & 0o027 != 0
            || !sock.file_type().is_socket()
            || sock.mode() & 0o007 != 0
            || (dir.uid() != 0 && dir.uid() != sock.uid())
        {
            return Err(OFFLINE);
        }
        Client::builder()
            .unix_socket(path)
            .no_proxy()
            .redirect(reqwest::redirect::Policy::none())
            .retry(reqwest::retry::never())
            .timeout(std::time::Duration::from_secs(12))
            .build()
            .map(Self)
            .map_err(|_| OFFLINE)
    }
    #[cfg(not(target_os = "linux"))]
    fn restricted(_: bool) -> Result<Self, Failure> {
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
    let since = Utc::now() - chrono::Duration::minutes(30);
    let mut sent = 0;
    if registration {
        sent += dispatch_batch(db, mail, Purpose::Enrollment, since)
            .await?
            .sent;
    }
    Ok(sent
        + dispatch_batch(db, mail, Purpose::Recovery, since)
            .await?
            .sent)
}

#[derive(Default)]
pub struct Batch {
    pub sent: usize,
    pub failed: usize,
}

/// Claim at most ten eligible requests. Commit each digest before sending.
/// A second worker or a concurrent request cannot reuse a claim.
pub async fn dispatch_batch(
    db: &PgPool,
    mail: &dyn VerificationMail,
    kind: Purpose,
    since: DateTime<Utc>,
) -> Result<Batch, Failure> {
    let mut batch = Batch::default();
    let until: chrono::DateTime<chrono::Utc> =
        sqlx::query_scalar("SELECT now()").fetch_one(db).await?;
    let (claim, release) = match kind {
        Purpose::Enrollment => (
            r#"WITH due AS (
 SELECT e.email FROM jkc_identity.enrollment e
 WHERE e.requested_at >= $1 AND e.requested_at > now()-interval '30 minutes'
 AND e.requested_at<=$3 AND e.digest IS NULL AND e.attempts<3 AND e.next_attempt<=$3
 AND NOT EXISTS(SELECT 1 FROM jkc_identity.accounts a WHERE a.email=e.email)
 ORDER BY e.requested_at,e.email LIMIT 1 FOR UPDATE OF e SKIP LOCKED)
 UPDATE jkc_identity.enrollment e SET digest=$2, expires_at=now()+interval '15 minutes',
 attempts=e.attempts+1,next_attempt=now()+interval '1 minute'*(e.attempts+1)
 FROM due WHERE e.email=due.email RETURNING e.email"#,
            "UPDATE jkc_identity.enrollment SET digest=NULL,expires_at=NULL WHERE digest=$1",
        ),
        Purpose::Recovery => (
            r#"WITH due AS (
 SELECT r.account_id,a.email FROM jkc_identity.recovery r JOIN jkc_identity.accounts a ON a.id=r.account_id
 WHERE a.state='active' AND r.requested_at >= $1 AND r.requested_at>now()-interval '30 minutes'
 AND r.requested_at<=$3 AND r.digest IS NULL AND r.attempts<3 AND r.next_attempt<=$3
 ORDER BY r.requested_at,r.account_id LIMIT 1 FOR UPDATE OF r SKIP LOCKED)
 UPDATE jkc_identity.recovery r SET digest=$2,expires_at=now()+interval '15 minutes',
 attempts=r.attempts+1,next_attempt=now()+interval '1 minute'*(r.attempts+1)
 FROM due WHERE r.account_id=due.account_id RETURNING due.email"#,
            "UPDATE jkc_identity.recovery SET digest=NULL,expires_at=NULL WHERE digest=$1",
        ),
    };
    for _ in 0..10 {
        let token = random_token();
        let key = digest(&token);
        let Some(to) = sqlx::query_scalar::<_, String>(claim)
            .bind(since)
            .bind(&key)
            .bind(until)
            .fetch_optional(db)
            .await?
        else {
            break;
        };
        if email(&to).is_ok_and(|address| address == to)
            && mail.send(&to, kind, &token).await.is_ok()
        {
            batch.sent += 1;
        } else {
            sqlx::query(release).bind(&key).execute(db).await?;
            batch.failed += 1;
            // Stop after the first provider error rather than consuming the whole queue.
            break;
        }
    }
    Ok(batch)
}
// Exercise the exact Rust wire client and Node request handler without TCP,
// real providers, message logging or an extra service in production.
#[cfg(all(test, windows))]
#[tokio::test]
#[ignore = "test-isolated.ps1 -Cloud with Node 24 and offline SDK cache"]
async fn sdk_pipe() {
    use std::{
        io::Read,
        os::windows::process::CommandExt,
        process::{Child, Command, Stdio},
    };
    struct Fixture(Child);
    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = self.0.kill();
            let _ = self.0.wait();
        }
    }
    let pipe = format!(r"\\.\pipe\jkc-{}", Uuid::new_v4());
    let script = r#"
 import {createServer} from 'node:http';
 import {requestHandler} from './cloud/adapters.ts';
 const objects=new Map();
 const options={
   mail:{sender:'sender@example.invalid',client:{async singleSendMail(req){
      if(req.toAddress!=='target@example.invalid' || !req.textBody ||
        !['金快查 · 验证邮箱','金快查 · 重置密码'].includes(req.subject))throw Error();
      return {statusCode:200};
   }}},
   storage:{async put(key,b,opts){
     if(opts.headers['x-oss-object-acl']!=='private')throw Error();
     objects.set(key,b); return {res:{status:200}};
   },async get(key){
     if(!objects.has(key))throw Error();
     return {res:{status:200},content:objects.get(key)};
   }}
 };
 setTimeout(()=>process.exit(1),20000);
 createServer(requestHandler(options)).listen(process.argv[1],()=>process.stdout.write('R'));
 "#;
    let mut child = Fixture(
        Command::new("node")
            .args(["--input-type=module", "--eval", script, &pipe])
            .current_dir(env!("CARGO_MANIFEST_DIR"))
            .creation_flags(0x08000000)
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .spawn()
            .expect("start local adapter"),
    );
    let mut ready = [0];
    child
        .0
        .stdout
        .take()
        .unwrap()
        .read_exact(&mut ready)
        .expect("adapter readiness");
    assert_eq!(ready, [b'R']);
    let bridge = LocalSdk(
        Client::builder()
            .windows_named_pipe(pipe)
            .no_proxy()
            .redirect(reqwest::redirect::Policy::none())
            .retry(reqwest::retry::never())
            .timeout(std::time::Duration::from_secs(5))
            .build()
            .unwrap(),
    );
    for kind in [Purpose::Enrollment, Purpose::Recovery] {
        assert!(bridge
            .send("target@example.invalid", kind, &random_token())
            .await
            .is_ok());
    }
    assert!(bridge
        .send(
            "bad,recipient@example.invalid",
            Purpose::Recovery,
            &random_token()
        )
        .await
        .is_err());
    let (owner, obj) = (Uuid::new_v4(), Uuid::new_v4());
    let png = b"\x89PNG\r\n\x1a\n".to_vec();
    bridge.put(owner, obj, png.clone()).await.unwrap();
    assert_eq!(bridge.get(owner, obj).await.unwrap(), png);
    assert!(bridge.get(Uuid::new_v4(), obj).await.is_err());
}
