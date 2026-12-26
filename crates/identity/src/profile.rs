use super::*;
use async_trait::async_trait;
use axum::body::Bytes;
use std::io::Cursor;

/// The adapter owns the bucket and endpoint. Clients never supply paths or URLs.
#[async_trait]
pub trait PrivateAvatars: Send + Sync {
    async fn put(&self, owner: Uuid, object: Uuid, png: Vec<u8>) -> Result<(), StorageError>;
    async fn get(&self, owner: Uuid, object: Uuid) -> Result<Vec<u8>, StorageError>;
}
#[derive(Debug)]
pub struct StorageError;

#[derive(Deserialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Edit {
    nickname: String,
}
pub(super) async fn edit(State(app): State<App>, h: HeaderMap, body: Body<Edit>) -> Reply {
    let db = app.db()?;
    let u = current(db, &h).await?;
    let name = input(body)?.nickname;
    let name = name.trim();
    if name.chars().count() > 32 || name.chars().any(char::is_control) || name.contains(['<', '>'])
    {
        return Err(BAD);
    }
    sqlx::query("UPDATE jkc_identity.accounts SET nickname=$1 WHERE id=$2 AND state='active'")
        .bind(name)
        .bind(u.id)
        .execute(db)
        .await?;
    ok(json!(current(db, &h).await?))
}
// Decode and re-encode a bounded image without user-controlled ancillary chunks.
fn cleaned(bytes: &[u8]) -> Result<Vec<u8>, Failure> {
    let mut decoder = png::Decoder::new(Cursor::new(bytes));
    decoder.set_limits(png::Limits {
        bytes: 4 * 1024 * 1024,
    });
    decoder.set_transformations(png::Transformations::normalize_to_color8());
    let mut r = decoder.read_info().map_err(|_| BAD)?;
    if r.info().width > 512 || r.info().height > 512 || r.info().animation_control.is_some() {
        return Err(BAD);
    }
    let mut buf = vec![0; r.output_buffer_size().ok_or(BAD)?];
    let frame = r.next_frame(&mut buf).map_err(|_| BAD)?;
    let mut result = Vec::new();
    let mut encoder = png::Encoder::new(&mut result, frame.width, frame.height);
    encoder.set_color(frame.color_type);
    encoder.set_depth(frame.bit_depth);
    encoder
        .write_header()
        .map_err(|_| BAD)?
        .write_image_data(&buf[..frame.buffer_size()])
        .map_err(|_| BAD)?;
    Ok(result)
}
pub(super) async fn upload(
    State(app): State<App>,
    h: HeaderMap,
    bytes: Result<Bytes, axum::extract::rejection::BytesRejection>,
) -> Reply {
    let db = app.db()?;
    let u = current(db, &h).await?;
    let storage = app.avatars.as_ref().ok_or(OFFLINE)?;
    if h.get("content-type").and_then(|x| x.to_str().ok()) != Some("image/png") {
        return Err(BAD);
    }
    let body = bytes.map_err(|_| BAD)?;
    let data = tokio::task::spawn_blocking(move || cleaned(&body))
        .await
        .map_err(|_| OFFLINE)??;
    let object = Uuid::new_v4();
    storage.put(u.id, object, data).await.map_err(|_| OFFLINE)?;
    sqlx::query_scalar::<_, Uuid>(
        "UPDATE jkc_identity.accounts SET avatar_id=$1 WHERE id=$2 AND state='active' RETURNING id",
    )
    .bind(object)
    .bind(u.id)
    .fetch_optional(db)
    .await?
    .ok_or(AUTH)?;
    ok(json!({"has_avatar":true}))
}
pub(super) async fn avatar(State(app): State<App>, h: HeaderMap) -> Result<Response, Failure> {
    let db = app.db()?;
    let u = current(db, &h).await?;
    let storage = app.avatars.as_ref().ok_or(OFFLINE)?;
    let obj: Option<Uuid> =
        sqlx::query_scalar("SELECT avatar_id FROM jkc_identity.accounts WHERE id=$1")
            .bind(u.id)
            .fetch_one(db)
            .await?;
    let bytes = storage
        .get(u.id, obj.ok_or(Failure(StatusCode::NOT_FOUND))?)
        .await
        .map_err(|_| OFFLINE)?;
    Ok((
        [
            ("content-type", "image/png"),
            ("x-content-type-options", "nosniff"),
        ],
        bytes,
    )
        .into_response())
}
