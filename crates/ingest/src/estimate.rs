use crate::{
    quote, valid,
    vendor::{Fault, Result, Vendor},
};
use chrono::{Datelike, NaiveDate, NaiveDateTime};
use serde_json::{json, Value};
use sqlx::PgPool;
use std::collections::{BTreeMap, BTreeSet};

#[derive(sqlx::FromRow)]
struct Basis {
    revision: Option<i64>,
    code: String,
    name: String,
    fund_type: Option<String>,
    mapped: Option<Value>,
    mapped_date: Option<NaiveDate>,
    nav: f64,
    nav_date: NaiveDate,
    index_code: Option<String>,
    report_date: Option<NaiveDate>,
    holdings: Option<Value>,
}
struct Portfolio {
    revision: i64,
    code: String,
    nav: f64,
    nav_date: NaiveDate,
    weights: Vec<(String, f64)>,
    index: Option<String>,
}

pub(crate) async fn collect(
    pool: &PgPool,
    vendor: &Vendor,
    codes: &[String],
    at: NaiveDateTime,
) -> Result<Value> {
    if codes.is_empty() {
        return Err(Fault::Invalid);
    }
    let basis=sqlx::query_as::<_,Basis>("SELECT s.code,s.nav::float8,d.nav_date,i.name,i.fund_type,i.index_code,h.report_date,h.holdings,
            proof.revision, legacy.mapped_date, legacy.mapped
        FROM fund_snapshot s JOIN fund_info i USING(code) LEFT JOIN fund_holdings h USING(code)
        LEFT JOIN ingest_holding_evidence proof ON proof.code=h.code AND proof.quarter=h.quarter
           AND proof.report_date=h.report_date AND proof.holdings=h.holdings
        JOIN fund_daily d ON d.code=s.code AND d.trade_date=s.trade_date
        LEFT JOIN LATERAL (
          SELECT m.report_date mapped_date,jsonb_agg(jsonb_build_object('code',m.asset_code,'pct',m.weight,'market',a.market)
            ORDER BY m.weight DESC,m.asset_code) mapped
          FROM fund_asset_map m LEFT JOIN asset_master a ON a.code=m.asset_code
          WHERE m.fund_code=s.code AND m.report_date=(SELECT max(report_date) FROM fund_asset_map WHERE fund_code=s.code)
          GROUP BY m.report_date
        ) legacy ON true
        WHERE s.code=ANY($1) AND s.nav>0 AND d.nav_date BETWEEN $2::date-14 AND $2::date
        AND coalesce((SELECT nav FROM fund_est_verified WHERE code=s.code AND trade_date=$2 ORDER BY snapshot_time LIMIT 1),s.nav)=s.nav")
        .bind(codes).bind(at.date()).fetch_all(pool).await?;
    if basis.len() != codes.len() {
        return Err(Fault::Stale);
    }
    let mut symbols = BTreeSet::new();
    let mut funds = Vec::new();
    let indices: BTreeMap<String, String> =
        serde_json::from_str(include_str!("indices.json")).map_err(|_| Fault::Invalid)?;
    for b in basis {
        let identity = format!(
            "{} {} {}",
            b.name,
            b.fund_type.as_deref().unwrap_or(""),
            b.index_code.as_deref().unwrap_or("")
        )
        .to_uppercase();
        if [
            "QDII",
            "海外",
            "全球",
            "境外",
            "纳斯达克",
            "纳指",
            "港股",
            "恒生",
            "恒指",
            "中概",
            "香港",
            "美国",
            "美股",
            "标普",
            "日经",
            "日本",
            "越南",
            "印度",
            "德国",
            "法国",
            "欧洲",
            "东南亚",
        ]
        .iter()
        .any(|x| identity.contains(x))
        {
            return Err(Fault::Unsupported);
        }
        let revision = b.revision.ok_or(Fault::Unverified)?;
        let date = b.report_date.ok_or(Fault::Unverified)?;
        let source = b
            .holdings
            .as_ref()
            .and_then(Value::as_array)
            .filter(|v| !v.is_empty())
            .ok_or(Fault::Unverified)?;
        if !(0..=200).contains(&(at.date() - date).num_days()) {
            return Err(Fault::Stale);
        }
        if let Some(mapped) = b.mapped {
            // Any overseas leg blocks valuation even when absent from the F10 table.
            let rows = mapped.as_array().ok_or(Fault::Invalid)?;
            for r in rows {
                let code = r["code"].as_str().ok_or(Fault::Invalid)?;
                let market = r["market"].as_str().ok_or(Fault::Unsupported)?;
                domestic(code, market)?;
            }
            // Legacy dates may be quarter-start-month dates or a fabricated default.
            // They never grant eligibility or replace the independently dated positions.
            let mapped_day = b.mapped_date.ok_or(Fault::Invalid)?;
            if mapped_day > date {
                return Err(Fault::Unverified);
            }
            if mapped_day.year() == date.year()
                && mapped_day.quarter() == date.quarter()
                && (rows.len() != source.len()
                    || !source.iter().all(|p| {
                        rows.iter().any(|r| {
                            let code = r["code"].as_str().unwrap_or_default();
                            let bare = code
                                .strip_prefix("sh")
                                .or_else(|| code.strip_prefix("sz"))
                                .unwrap_or(code);
                            p["code"] == bare && p["pct"].as_f64() == r["pct"].as_f64()
                        })
                    }))
            {
                return Err(Fault::Invalid);
            }
        }
        let mut weights = vec![];
        {
            let rows = source;
            if rows.len() > 10 {
                return Err(Fault::Unsupported);
            }
            let mut unique = BTreeSet::new();
            for row in rows {
                let stock = row["code"].as_str().ok_or(Fault::Invalid)?;
                if !unique.insert(stock) {
                    return Err(Fault::Invalid);
                }
                let market = row["market"].as_str().unwrap_or(if stock.starts_with('6') {
                    "SH"
                } else {
                    "SZ"
                });
                let sym = domestic(stock, market)?;
                let weight = row["pct"]
                    .as_f64()
                    .filter(|w| *w > 0. && *w <= 100.)
                    .ok_or(Fault::Invalid)?;
                weights.push((sym.clone(), weight));
                symbols.insert(sym);
            }
        }
        if weights.iter().map(|(_, w)| w).sum::<f64>() > 100.05 {
            return Err(Fault::Invalid);
        }
        let index = match b
            .index_code
            .filter(|v| !v.trim().is_empty() && !v.contains("无跟踪"))
        {
            Some(k) => Some(indices.get(&k).cloned().ok_or(Fault::Unsupported)?),
            None => None,
        };
        if let Some(idx) = &index {
            symbols.insert(idx.clone());
        }
        if weights.is_empty() && index.is_none() {
            return Err(Fault::Invalid);
        }
        funds.push(Portfolio {
            revision,
            code: b.code,
            nav: b.nav,
            nav_date: b.nav_date,
            weights,
            index,
        });
    }
    let names: Vec<_> = symbols.into_iter().collect();
    let mut changes = BTreeMap::new();
    let mut observed = BTreeMap::new();
    let lines = vendor.quotes(&names).await?;
    #[cfg(not(test))]
    let at = crate::worker::now();
    for line in lines {
        let sym = line
            .strip_prefix("v_")
            .and_then(|s| s.split_once('='))
            .ok_or(Fault::Invalid)?
            .0;
        let q = quote(&line, at).ok_or(Fault::Invalid)?;
        if (at - q.observed).num_seconds() >= 360 {
            return Err(Fault::Stale);
        }
        if observed.insert(sym.to_owned(), q.observed).is_some() {
            return Err(Fault::Invalid);
        }
        changes.insert(
            sym.to_owned(),
            q.data["change_pct"].as_f64().ok_or(Fault::Invalid)?,
        );
    }
    if changes.len() != names.len() {
        return Err(Fault::Invalid);
    }
    let mut out = vec![];
    for fund in funds {
        let pairs: Vec<_> = fund
            .weights
            .iter()
            .map(|(s, w)| (*w, changes.get(s).copied()))
            .collect();
        let index = fund.index.as_ref().and_then(|s| changes.get(s).copied());
        let e = jkc_market::math::estimate(fund.nav, &pairs, index)
            .filter(|e| e.meaningful() && e.nav > 0.)
            .ok_or(Fault::Invalid)?;
        let hc: f64 = pairs
            .iter()
            .map(|(w, p)| w * p.unwrap_or_default() / 100.)
            .sum();
        let times: BTreeMap<_, _> = fund
            .weights
            .iter()
            .map(|(s, _)| s)
            .chain(fund.index.iter())
            .map(|s| (s, observed[s]))
            .collect();
        let inputs = json!({"model":"jkc_market.estimate.v1","base":fund.nav,"nav_date":fund.nav_date,"weights":fund.weights,
             "pairs":pairs,"index":fund.index,"index_change":index,"observed_beijing":times});
        out.push(json!({"inputs":inputs,"revision":fund.revision,"code":fund.code,"nav":e.base,"est_nav":e.nav,"est_change_pct":e.change_pct,
            "coverage":e.coverage,"holdings_contrib":hc,"index_contrib":(100.-e.coverage)*index.unwrap_or_default()/100.}));
    }
    Ok(Value::Array(out))
}

fn domestic(code: &str, market: &str) -> Result<String> {
    let name = market.trim().to_ascii_uppercase();
    let bare = code
        .strip_prefix("sh")
        .or_else(|| code.strip_prefix("sz"))
        .unwrap_or(code);
    if !valid(bare) {
        return Err(Fault::Unsupported);
    }
    let expected = match bare.as_bytes()[0] {
        b'6' => "SH",
        b'0' | b'3' => "SZ",
        _ => return Err(Fault::Unsupported),
    };
    let symbol = format!("{}{bare}", expected.to_ascii_lowercase());
    if name != expected || (code != bare && code != symbol) {
        return Err(Fault::Unsupported);
    }
    Ok(symbol)
}
