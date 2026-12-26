//! Offline, trusted sources only. Credentials never enter history or email matching.
use super::*;

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct LegacyUser {
    pub id: Uuid,
    pub email: String,
    pub nickname: String,
    pub role: String,
    pub status: String,
    pub avatar_ref: Option<String>,
    pub created_at: Option<DateTime<Utc>>,
    pub last_login: Option<DateTime<Utc>>,
    pub fund_favorites: Vec<Favorite>,
    pub user_watchlist: Vec<Favorite>,
    pub settings: Option<Settings>,
}
#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Favorite {
    pub fund_code: String,
    pub added_at: Option<DateTime<Utc>>,
    pub sort_order: Option<i32>,
}

/// Atomic per UUID. Duplicate or conflicting input is rejected without changing live data.
pub async fn stage(pool: &PgPool, row: &LegacyUser) -> Result<(), Failure> {
    let mut tx = pool.begin().await?;
    insert(&mut tx, row, None).await?;
    tx.commit().await?;
    Ok(())
}

/// Only trusted database adapters may supply a confirmed credential. It is
/// deliberately excluded from the serialized profile and migration history.
pub async fn insert(
    tx: &mut sqlx::Transaction<'_, sqlx::Postgres>,
    row: &LegacyUser,
    confirmed_bcrypt: Option<&str>,
) -> Result<(), Failure> {
    let address = email(&row.email)?;
    if let Some(hash) = confirmed_bcrypt {
        let parts = hash.parse::<bcrypt::HashParts>().map_err(|_| BAD)?;
        if !(4..=14).contains(&parts.get_cost()) || hash.len() != 60 {
            return Err(BAD);
        }
    }
    if row.id.is_nil()
        || !matches!(row.status.as_str(), "active" | "banned")
        || !matches!(row.role.as_str(), "admin" | "user")
        || row
            .avatar_ref
            .as_ref()
            .is_some_and(|v| v.contains(['?', '#']))
    {
        return Err(BAD);
    }
    if let Some(s) = &row.settings {
        s.validate()?
    }
    let state = if row.status == "banned" {
        "banned"
    } else if confirmed_bcrypt.is_some() {
        "active"
    } else {
        "pending"
    };

    sqlx::query_scalar::<_,Uuid>("INSERT INTO jkc_identity.accounts(id,email,nickname,state,password_hash,last_login) VALUES($1,$2,$3,$4,$5,$6) ON CONFLICT DO NOTHING RETURNING id")
 .bind(row.id).bind(address).bind(&row.nickname).bind(state).bind(confirmed_bcrypt).bind(row.last_login).fetch_optional(&mut **tx).await?.ok_or(Failure(StatusCode::CONFLICT))?;
    sqlx::query("INSERT INTO jkc_identity.legacy(account_id,source,source_role,source_status,snapshot,confirmed,source_revision)
      VALUES($1,'supabase+backend-v2',$2,$3,$4,$5,$6)")
      .bind(row.id).bind(&row.role).bind(&row.status).bind(json!(row))
      .bind(confirmed_bcrypt.is_some()).bind(revision(row.id,confirmed_bcrypt)).execute(&mut **tx).await?;
    for f in row.fund_favorites.iter().chain(&row.user_watchlist) {
        if !code_ok(&f.fund_code) {
            return Err(BAD);
        }
        sqlx::query("INSERT INTO jkc_identity.watchlist(account_id,fund_code,added_at) VALUES($1,$2,coalesce($3,clock_timestamp())) ON CONFLICT DO NOTHING")
 .bind(row.id).bind(&f.fund_code).bind(f.added_at).execute(&mut **tx).await?;
    }
    if let Some(p) = &row.settings {
        sqlx::query("INSERT INTO jkc_identity.settings(account_id,prefs) VALUES($1,$2)")
            .bind(row.id)
            .bind(json!(p))
            .execute(&mut **tx)
            .await?;
    }

    Ok(())
}

// Bind the imported credential version to this UUID. Keep this marker separate
// from the original profile and from the current (possibly upgraded) credential.
fn revision(id: Uuid, source: Option<&str>) -> Vec<u8> {
    Sha256::new()
        .chain_update(b"jkc-source-v1")
        .chain_update(id.as_bytes())
        .chain_update(source.unwrap_or_default().as_bytes())
        .finalize()
        .to_vec()
}

/// Counts are supplied independently from a reviewed source inventory.
#[derive(Debug, Default, PartialEq, Eq, Clone, Copy)]
pub struct Inventory {
    pub users: i64,
    pub verified: i64,
    pub favorites: i64,
    pub owners: i64,
    pub settings: i64,
}

/// Run on a controlled server with separate read-only source and isolated target pools.
/// An exact repeat preserves all live changes, including upgraded hashes.
pub async fn transfer(
    source: &PgPool,
    target: &PgPool,
    expected: Inventory,
    apply: bool,
) -> Result<i64, Failure> {
    let mut read = source.begin().await?;
    sqlx::query("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY")
        .execute(&mut *read)
        .await?;
    let value: sqlx::types::Json<Bundle> =
        sqlx::query_scalar(SOURCE_SQL).fetch_one(&mut *read).await?;
    read.commit().await?;
    value.0.import(target, expected, apply).await
}

/// The Management API and direct connection use precisely the same statement.
pub const SOURCE_SQL: &str = include_str!("source.sql");

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
struct Record {
    #[serde(deserialize_with = "projected")]
    profile: LegacyUser,
    confirmed: bool,
    #[serde(deserialize_with = "Deserialize::deserialize")]
    credential: Option<String>,
}

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Bundle {
    users: i64,
    profiles: i64,
    verified: i64,
    favorites: i64,
    owners: i64,
    settings: i64,
    mfa: i64,
    rows: Vec<Record>,
}

fn projected<'de, D: serde::Deserializer<'de>>(d: D) -> Result<LegacyUser, D::Error> {
    use serde::de::Error;
    let value = Value::deserialize(d)?;
    for key in ["avatar_ref", "last_login", "created_at", "settings"] {
        if value.get(key).is_none() {
            return Err(D::Error::custom("missing projection"));
        }
    }
    if value["fund_favorites"]
        .as_array()
        .is_some_and(|rows| rows.iter().any(|item| item.get("added_at").is_none()))
    {
        return Err(D::Error::custom("incomplete favorites"));
    }
    serde_json::from_value(value).map_err(|_| D::Error::custom("invalid projection"))
}
impl Bundle {
    pub async fn import(
        self,
        target: &PgPool,
        expected: Inventory,
        apply: bool,
    ) -> Result<i64, Failure> {
        if expected.users < 1
            || self.mfa != 0
            || self.users != expected.users
            || self.profiles != expected.users
            || self.verified != expected.verified
            || self.favorites != expected.favorites
            || self.owners != expected.owners
            || self.settings != expected.settings
            || self.rows.len() as i64 != expected.users
        {
            return Err(BAD);
        }
        let mut tx = target.begin().await?;
        sqlx::query("SELECT pg_advisory_xact_lock(183562,4)")
            .execute(&mut *tx)
            .await?;
        let mut seen = Inventory::default();
        let mut inserted = 0;
        let mut unique = std::collections::HashSet::new();
        for Record {
            profile: row,
            confirmed,
            credential,
        } in self.rows
        {
            if confirmed != credential.is_some() || !unique.insert(row.id) {
                return Err(BAD);
            }
            seen.users += 1;
            seen.verified += i64::from(confirmed);
            seen.favorites += row.fund_favorites.len() as i64;
            seen.owners += i64::from(!row.fund_favorites.is_empty());
            seen.settings += i64::from(row.settings.is_some());
            let previous:Option<(Value,bool,String,bool)>=sqlx::query_as(
              "SELECT l.snapshot,l.confirmed,a.email,l.source_revision IS NOT DISTINCT FROM $2
               FROM jkc_identity.legacy l JOIN jkc_identity.accounts a ON a.id=l.account_id WHERE l.account_id=$1")
              .bind(row.id).bind(revision(row.id,credential.as_deref())).fetch_optional(&mut *tx).await?;
            if let Some((original, verified, account, unchanged)) = previous {
                if !unchanged
                    || original != json!(row)
                    || verified != confirmed
                    || account != email(&row.email)?
                {
                    return Err(Failure(StatusCode::CONFLICT));
                }
                continue;
            }
            insert(&mut tx, &row, credential.as_deref()).await?;
            inserted += 1;
        }
        if seen != expected {
            return Err(BAD);
        }
        let total: i64 = sqlx::query_scalar("SELECT count(*) FROM jkc_identity.legacy")
            .fetch_one(&mut *tx)
            .await?;
        if total != expected.users {
            return Err(BAD);
        }
        if apply {
            tx.commit().await?
        } else {
            tx.rollback().await?
        }
        Ok(inserted)
    }
}
