use super::*;
#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(super) struct Condition {
    op: String,
    conditions: Vec<Predicate>,
}
#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Predicate {
    field: String,
    op: String,
    value: f64,
}
impl Condition {
    pub(super) fn valid(&self) -> bool {
        matches!(self.op.as_str(), "and" | "or")
            && (1..=8).contains(&self.conditions.len())
            && self.conditions.iter().all(|p| {
                matches!(
                    p.field.as_str(),
                    "close"
                        | "price"
                        | "nav"
                        | "premium_rate"
                        | "turnover_rate"
                        | "change_pct"
                        | "amount"
                        | "volume"
                ) && matches!(p.op.as_str(), ">" | "<" | ">=" | "<=" | "==" | "!=")
                    && p.value.is_finite()
            })
    }
}

/// Aggregate only. A rule with no usable input is not a negative match.
#[derive(Debug)]
pub struct Evaluation {
    pub cursor: i64,
    pub triggered: i64,
    pub missing: i64,
    pub unmatched: i64,
}

pub async fn evaluate_batch(pool: &PgPool, cursor: i64) -> Result<(i64, i64), sqlx::Error> {
    let r = evaluate_page(pool, cursor, false).await?;
    Ok((r.cursor, r.triggered))
}
pub async fn evaluate_projection(pool: &PgPool, cursor: i64) -> Result<(i64, i64), sqlx::Error> {
    let r = evaluate_page(pool, cursor, true).await?;
    Ok((r.cursor, r.triggered))
}
pub async fn evaluate_page(
    pool: &PgPool,
    cursor: i64,
    projection: bool,
) -> Result<Evaluation, sqlx::Error> {
    let mut tx = pool.begin().await?;
    sqlx::query("SET LOCAL statement_timeout='5s'")
        .execute(&mut *tx)
        .await?;
    let source = if projection {
        "jkc_ops.fund_projection"
    } else if sqlx::query_scalar::<_, bool>(
        "SELECT to_regclass('public.ingest_alert_snapshot') IS NOT NULL",
    )
    .fetch_one(&mut *tx)
    .await?
    {
        "public.ingest_alert_snapshot"
    } else {
        "public.fund_snapshot"
    };
    let template = include_str!("evaluate.sql");
    let sql = if source == "public.fund_snapshot" {
        template.to_string()
    } else {
        let (before, rest) = template
            .split_once("/*begin-source*/")
            .expect("source start");
        let (_, after) = rest.split_once("/*end-source*/").expect("source end");
        format!("{before} SELECT code,trade_date,close,nav,premium_rate,turnover_rate,change_pct,amount,volume,nav_date,nav_type FROM {source} {after}")
    };
    let (cursor, triggered, missing, unmatched): (i64, i64, i64, i64) = sqlx::query_as(&sql)
        .bind(cursor)
        .fetch_one(&mut *tx)
        .await?;
    tx.commit().await?;
    Ok(Evaluation {
        cursor,
        triggered,
        missing,
        unmatched,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn bounded_predicates() {
        for (field, op, expected) in [
            ("price", ">", true),
            ("nav", "==", true),
            ("user_id", "<", false),
            ("price", "unknown", false),
        ] {
            let c: Condition = serde_json::from_value(
                json!({"op":"or","conditions":[{"field":field,"op":op,"value":1.0}]}),
            )
            .unwrap();
            assert_eq!(c.valid(), expected);
        }
    }
}
