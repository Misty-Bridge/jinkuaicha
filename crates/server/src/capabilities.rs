use super::*;
pub(super) async fn get(State((mode, pool)): State<(Mode, Option<PgPool>)>) -> Response {
    let Some(db) = pool else {
        return error(StatusCode::SERVICE_UNAVAILABLE);
    };
    if !mode.ready(&db).await {
        return error(StatusCode::SERVICE_UNAVAILABLE);
    }
    let full = mode.accounts();
    let enabled = |name: &str, value: &str| std::env::var(name).as_deref() == Ok(value);
    let mail =
        full && enabled("JKC_MAIL_QUEUE", "enabled") && mode::authorized_marker("mail-ready");
    let recover = mail && allowed(&db, false).await;
    let register = mail && enabled("JKC_ALLOW_REGISTRATION", "1") && allowed(&db, true).await;
    let avatar = full
        && enabled("JKC_PRIVATE_AVATARS", "local-sdk")
        && mode::authorized_marker("avatar-ready")
        && jkc_identity::cloud::LocalSdk::connect().is_ok();
    Json(json!({"code":0,"message":"success","data":{
        "mode":if full {"accounts"} else {"identity"},
        "registration":register,"recovery":recover,"avatars":avatar,
        "management":false,"rules":false
    }}))
    .into_response()
}

async fn allowed(db: &PgPool, signup: bool) -> bool {
    sqlx::query_scalar::<_,bool>("SELECT
        has_column_privilege($1::text,$2::text,'INSERT') AND has_column_privilege($1,$2,'SELECT')
        AND has_table_privilege($1::text,'DELETE')
        AND NOT EXISTS (SELECT FROM unnest(ARRAY['digest','expires_at','requested_at']) c WHERE NOT has_column_privilege($1::text,c,'SELECT'))
        AND NOT EXISTS (SELECT FROM unnest(ARRAY['digest','expires_at','requested_at','attempts','next_attempt']) c WHERE NOT has_column_privilege($1::text,c,'UPDATE'))
        AND (NOT $3 OR NOT EXISTS (SELECT FROM unnest(ARRAY['id','email','password_hash','state']) c WHERE NOT has_column_privilege('jkc_identity.accounts',c,'INSERT')))")
        .bind(if signup {"jkc_identity.enrollment"} else {"jkc_identity.recovery"})
        .bind(if signup {"email"} else {"account_id"}).bind(signup)
        .fetch_one(db).await.unwrap_or(false)
}
