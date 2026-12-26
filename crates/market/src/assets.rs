use super::*;

#[derive(Deserialize)]
pub(super) struct Search {
    page: Option<u32>,
    size: Option<u32>,
    search: Option<String>,
    asset_type: Option<String>,
}

pub(super) async fn list(
    State(m): State<Market>,
    q: Result<Query<Search>, QueryRejection>,
) -> Reply {
    page(m, q, None).await
}
pub(super) async fn funds(
    State(m): State<Market>,
    Path(code): Path<String>,
    q: Result<Query<Search>, QueryRejection>,
) -> Reply {
    page(m, q, Some(code)).await
}
async fn page(m: Market, q: Result<Query<Search>, QueryRejection>, asset: Option<String>) -> Reply {
    let Query(q) = q.map_err(|_| bad())?;
    let page = q.page.unwrap_or(1);
    let size = q.size.unwrap_or(50);
    if page == 0 || !(1..=100).contains(&size) {
        return Err(bad());
    }
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let offset = i64::from(page - 1) * i64::from(size);
    let (source, order, key, kind) = if let Some(code) = asset {
        ("SELECT fam.fund_code,fam.weight,fi.name,fi.fund_type,fam.report_date FROM fund_asset_map fam
          JOIN fund_info fi ON fi.code=fam.fund_code WHERE fam.asset_code=$1 AND ($2::text IS NULL OR fi.fund_type=$2)",
         "weight DESC NULLS LAST,fund_code,report_date DESC",Some(code),None)
    } else {
        ("SELECT code,name,market,asset_type,updated_at FROM asset_master WHERE ($1::text IS NULL OR code LIKE $1 OR name LIKE $1)
          AND ($2::text IS NULL OR asset_type=$2)","code",q.search.map(|v|format!("%{v}%")),q.asset_type)
    };
    let sql=format!("WITH matches AS MATERIALIZED ({source})
        SELECT (SELECT count(*) FROM matches),coalesce(jsonb_agg(to_jsonb(p) ORDER BY {order}),'[]'::jsonb)
        FROM (SELECT * FROM matches ORDER BY {order} LIMIT $3 OFFSET $4) p");
    let (total, data) = sqlx::query_as::<_, (i64, Value)>(&sql)
        .bind(key)
        .bind(kind)
        .bind(i64::from(size))
        .bind(offset)
        .fetch_one(pool)
        .await
        .map_err(|_| unavailable())?;
    let mut out = success(data);
    out.0["meta"] = json!({"page":page,"size":size,"total":total,"total_pages":(total+i64::from(size)-1)/i64::from(size)});
    Ok(out)
}

pub(super) async fn detail(State(m): State<Market>, Path(code): Path<String>) -> Reply {
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    sqlx::query_scalar::<_,Value>("SELECT to_jsonb(a) FROM (SELECT code,name,market,asset_type,updated_at FROM asset_master WHERE code=$1) a")
        .bind(code).fetch_optional(pool).await.map_err(|_|unavailable())?.map(success)
        .ok_or_else(||fail(StatusCode::NOT_FOUND,"asset not found"))
}
pub(super) async fn chart(
    State(m): State<Market>,
    Path(code): Path<String>,
    q: Result<Query<Days>, QueryRejection>,
) -> Reply {
    let days = q.map_err(|_| bad())?.days.unwrap_or(30);
    if !(1..=365).contains(&days) {
        return Err(bad());
    }
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let data=sqlx::query_scalar::<_,Value>("SELECT to_jsonb(a) FROM (SELECT trade_date,CASE WHEN close>0 AND close<'Infinity'::numeric THEN close END AS close,change_pct,volume,amount FROM asset_daily WHERE code=$1 ORDER BY trade_date DESC LIMIT $2) a ORDER BY trade_date")
        .bind(code).bind(i64::from(days)).fetch_all(pool).await.map_err(|_|unavailable())?;
    Ok(success(data))
}
