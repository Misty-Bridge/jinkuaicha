//! Monetary amounts are integer cents. Percent and per-ten-thousand rates
//! use four decimal places. Carry fee fractions until final half-even rounding.
use super::*;

#[derive(Deserialize, Default)]
pub(super) struct Costs {
    commission_rate: Option<String>,
    commission_min: Option<String>,
    max_capital: Option<String>,
}

fn fixed(input: &str, digits: u32) -> Option<i128> {
    let (whole, frac) = input.split_once('.').unwrap_or((input, ""));
    if !whole.bytes().all(|b| b.is_ascii_digit()) || !frac.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let trimmed = frac.trim_end_matches('0');
    if trimmed.len() > digits as usize {
        return None;
    }
    let n = whole.parse::<u64>().ok()? as i128;
    if n >= 100_000_000_000_000 {
        return None;
    }
    let fraction = if trimmed.is_empty() {
        0
    } else {
        trimmed.parse::<i128>().ok()?
    };
    Some(n * 10_i128.pow(digits) + fraction * 10_i128.pow(digits - trimmed.len() as u32))
}

fn half_even(n: i128, d: i128) -> i128 {
    let q = n / d;
    let twice = (n % d).abs() * 2;
    if twice > d || (twice == d && q % 2 != 0) {
        q + n.signum()
    } else {
        q
    }
}
fn money(cents: i128) -> f64 {
    cents as f64 / 100.
}
fn pct(rate: i128) -> f64 {
    rate as f64 / 10000.
}

// Signed percentage in units of 0.0001 percentage points. Read the raw
// snapshot before display rounding, even if fees make the trade unavailable.
fn premium_units(row: &Value, current: Option<f64>) -> Option<i128> {
    let nav = row["nav"].as_f64().filter(|x| *x > 0.);
    let premium = if current.is_some() {
        math::premium(current, nav)
            .map(|p| (p * 10000.).round_ties_even() as i128)
            .filter(|n| n.abs_diff(0) < 10_000_000_000)
    } else {
        row["_profit_snapshot"].as_str().and_then(|s| {
            fixed(s.trim_start_matches('-'), 4).map(|v| if s.starts_with('-') { -v } else { v })
        })
    };
    premium.filter(|_| nav.is_some() && row["close"].as_f64().is_some_and(|v| v > 0.))
}

pub(super) fn attach_premium(row: &mut Value, current: Option<f64>) {
    let value = premium_units(row, current).map(pct);
    if let Some(fields) = row.as_object_mut() {
        fields.remove("_profit_snapshot");
        fields.insert("profit_premium_rate".into(), json!(value));
    }
}

pub(super) async fn profit(
    State(m): State<Market>,
    Path(code): Path<String>,
    q: Result<Query<Costs>, QueryRejection>,
) -> Reply {
    let Query(cost) = q.map_err(|_| bad())?;
    let commission = fixed(cost.commission_rate.as_deref().unwrap_or("1.5"), 4).ok_or_else(bad)?;
    let minimum = fixed(cost.commission_min.as_deref().unwrap_or("5"), 2).ok_or_else(bad)?;
    let max = fixed(cost.max_capital.as_deref().unwrap_or("1000"), 2)
        .filter(|n| *n > 0)
        .ok_or_else(bad)?;
    let pool = m.pool.as_ref().ok_or_else(unavailable)?;
    let code = code6(code)?;
    let sources = Sources::detect(&m, pool).await?;
    let joins = if sources.price {
        Sources {
            price: true,
            estimate: false,
        }
        .joins()
    } else {
        String::new()
    };
    let price = if sources.price {
        "qt.price"
    } else {
        "NULL::numeric"
    };
    let halted = if sources.price {
        "qt.suspended"
    } else {
        "NULL::boolean"
    };
    let sql = format!(
        "SELECT jsonb_build_object('current',{price},'name',s.name,'nav',s.nav,'close',s.close,
        '_profit_snapshot',s.premium_rate::text,
        'halted',coalesce({halted},(to_jsonb(s)->>'is_suspended')::boolean,to_jsonb(s)->>'suspension_status'='suspended',false),
        'status',coalesce(f.purchase_status,to_jsonb(s)->>'purchase_status'),'redeem_status',f.redeem_status,'limit',f.purchase_limit::text,
        'purchase',f.purchase_fee_rate::text,'redeem',f.redemption_fee_rate::text)
        FROM fund_snapshot s {joins} LEFT JOIN fund_fee f ON f.code=s.code WHERE s.code=$1",
    );
    let row = sqlx::query_scalar::<_, Value>(&sql)
        .bind(&code)
        .fetch_optional(pool)
        .await
        .map_err(|_| unavailable())?
        .ok_or_else(|| fail(StatusCode::NOT_FOUND, "fund not found"))?;
    let no = |reason: &str, limit: Option<i128>| {
        success(
            json!({"code":code,"available":false,"name":row["name"],"rate":0,"amount":0,"capital":0,
        "direction":if reason=="暂停申购"{reason}else{"不建议交易"},"reason":reason,
        "breakdown":{"purchase_limit":limit.map(money),"max_capital":money(max)}}),
        )
    };
    let feed = checked_feed(&m);
    let quote = feed.quotes.get(&code);
    if quote
        .and_then(|q| q.suspended)
        .or(row["halted"].as_bool())
        .unwrap_or(false)
    {
        return Ok(no("停牌，暂不测算", None));
    }
    let current = quote.and_then(|q| q.price).or(row["current"].as_f64());
    let Some(pr) = premium_units(&row, current) else {
        return Ok(no("数据不足", None));
    };
    if pr == 0 {
        return Ok(no("无折溢价", None));
    }
    let positive = pr > 0;
    let limit = if positive {
        let amount = row["limit"].as_str().and_then(|s| fixed(s, 2));
        if matches!(row["status"].as_str(), Some("暂停申购" | "suspended")) || amount == Some(0)
        {
            return Ok(no("暂停申购", Some(0)));
        }
        amount
    } else {
        if matches!(
            row["redeem_status"].as_str(),
            Some("暂停赎回" | "suspended")
        ) {
            return Ok(no("暂停赎回", None));
        }
        None
    };
    let capital = max.min(limit.unwrap_or(max));
    let (fee_key, fee_name, side, direction, loss, missing) = if positive {
        (
            "purchase",
            "purchase_fee",
            "sell_commission",
            "溢价套利",
            "交易成本高于溢价收益",
            "缺少有效申购费率",
        )
    } else {
        (
            "redeem",
            "redemption_fee",
            "buy_commission",
            "折价套利",
            "交易成本高于折价收益",
            "缺少有效赎回费率",
        )
    };
    let Some(fee) = row[fee_key].as_str().and_then(|s| fixed(s, 4)) else {
        return Ok(no(missing, limit));
    };
    const SCALE: i128 = 100_000_000;
    let raw = capital * commission;
    let actual = raw.max(minimum * SCALE);
    let net = capital * (pr.abs() - fee) * 100 - actual;
    if net <= 0 {
        return Ok(no(loss, limit));
    }
    let mut breakdown = json!({"commission_rate_pct":money(half_even(commission,100)),
        "raw_commission":money(half_even(raw,SCALE)),"actual_commission":money(half_even(actual,SCALE)),
        "is_min_commission":raw<actual,"purchase_limit":limit.map(money),"max_capital":money(max)});
    breakdown[if positive {
        "premium_rate"
    } else {
        "discount_rate"
    }] = json!(pct(pr.abs()));
    breakdown[format!("{fee_name}_rate")] = json!(pct(fee));
    breakdown[format!("{fee_name}_amount")] = json!(money(half_even(capital * fee, 1_000_000)));
    breakdown[format!("{side}_rate")] = json!(pct(half_even(actual, capital * 100)));
    breakdown[format!("{side}_amount")] = json!(money(half_even(actual, SCALE)));
    Ok(success(
        json!({"code":code,"available":true,"name":row["name"],"direction":direction,"capital":money(capital),
        "rate":pct(half_even(net,capital*100)),"amount":money(half_even(net,SCALE)),"breakdown":breakdown}),
    ))
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn decimal_ties() {
        assert_eq!(fixed("0.1250", 4), Some(1250));
        assert_eq!(fixed("0.125", 2), None);
        for (n, expected) in [(25, 2), (35, 4), (-25, -2), (-35, -4), (2675, 268)] {
            assert_eq!(half_even(n, 10), expected);
        }
    }
}
