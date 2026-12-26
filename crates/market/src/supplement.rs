use super::*;

fn reason(name: &str) -> Option<&'static str> {
    let name = name.to_uppercase();
    if name.contains("货币") {
        Some("货币基金不展示股票持仓")
    } else if name.contains('债') && !name.contains("QDII") {
        Some("债券基金主要持有债券资产，不展示股票持仓")
    } else if ["原油", "黄金", "白银", "贵金属", "大宗商品", "油气"]
        .iter()
        .any(|k| name.contains(k))
    {
        Some("商品基金主要持有期货/海外资产，不展示股票持仓")
    } else if name.contains("FOF") || name.contains("基金中基金") {
        Some("FOF基金主要持有其他基金份额，不展示股票持仓")
    } else {
        None
    }
}
pub(super) fn weights(data: &mut Value) {
    if let Some(items) = data["holdings"].as_array_mut() {
        for h in items.iter_mut().filter(|h| h.is_object()) {
            if h["weight"].is_null() {
                h["weight"] = h["pct"].clone()
            }
        }
    }
}

pub(super) async fn holdings(State(m): State<Market>, Path(code): Path<String>) -> Reply {
    let code = code6(code)?;
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let mut data=sqlx::query_scalar::<_,Value>("SELECT jsonb_build_object('code',$1::text,'name',coalesce(i.name,''),'quarter',h.quarter,
       'report_date',h.report_date,'updated_at',h.updated_at,'holdings',coalesce(h.holdings,'[]'::jsonb))
       FROM (VALUES(1)) dummy(n) LEFT JOIN fund_info i ON i.code=$1 LEFT JOIN fund_holdings h ON h.code=$1")
        .bind(code).fetch_one(pool).await.map_err(|_|unavailable())?;
    weights(&mut data);
    if let Some(holdings) = data["holdings"].as_array() {
        let total: f64 = holdings.iter().filter_map(|v| v["weight"].as_f64()).sum();
        if holdings.is_empty() {
            data["no_holdings_reason"] = json!(data["name"].as_str().and_then(reason))
        } else if total < 30. {
            data["no_holdings_reason"] = json!(format!(
                "十大权重之和仅 {total:.1}%，数据不完整（常见于指数基金持仓分散）"
            ))
        }
    }
    Ok(success(data))
}

pub(super) async fn estimate(State(m): State<Market>, Path(code): Path<String>) -> Reply {
    let code = code6(code)?;
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let feed = (m.feed)();
    if let Some(q) = feed.quotes.get(&code) {
        if let (Some(e), Some(time)) = (
            q.estimate.filter(|e| e.meaningful()),
            q.estimate_time.as_ref(),
        ) {
            return Ok(success(
                json!({"code":code,"nav":e.base,"est_nav":e.nav,"est_change_pct":e.change_pct,
                "coverage":e.coverage,"est_nav_time":time,"source":"feed"}),
            ));
        }
    }
    let sources = Sources::detect(&m, pool).await?;
    if !sources.estimate {
        return Ok(success(Value::Null));
    }
    let joins = Sources {
        price: false,
        estimate: true,
    }
    .joins();
    let sql = format!(
        "SELECT to_jsonb(ev)||jsonb_build_object('code',s.code,'source','slice')
        FROM fund_snapshot s {joins} WHERE s.code=$1 AND ev.est_nav IS NOT NULL"
    );
    let data = sqlx::query_scalar::<_, Value>(&sql)
        .bind(code)
        .fetch_optional(pool)
        .await
        .map_err(|_| unavailable())?;
    Ok(success(data))
}
