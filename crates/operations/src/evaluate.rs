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

/// Evaluate up to 50 active rules against today's closing snapshot.
/// Return the pagination cursor, resetting to zero at the end of the scan.
pub async fn evaluate_batch(pool: &PgPool, cursor: i64) -> Result<(i64, i64), sqlx::Error> {
    run(pool, cursor, include_str!("evaluate.sql")).await
}
pub async fn evaluate_projection(pool: &PgPool, cursor: i64) -> Result<(i64, i64), sqlx::Error> {
    let sql =
        include_str!("evaluate.sql").replace("public.fund_snapshot", "jkc_ops.fund_projection");
    run(pool, cursor, &sql).await
}
async fn run(pool: &PgPool, cursor: i64, sql: &str) -> Result<(i64, i64), sqlx::Error> {
    let mut tx = pool.begin().await?;
    sqlx::query("SET LOCAL statement_timeout='5s'")
        .execute(&mut *tx)
        .await?;
    let result = sqlx::query_as(sql).bind(cursor).fetch_one(&mut *tx).await?;
    tx.commit().await?;
    Ok(result)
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
