use crate::{
    number, valid,
    vendor::{Fault, Result},
    Job,
};
use chrono::{Datelike, NaiveDate};
use scraper::{ElementRef, Html, Selector};
use serde_json::{json, Value};
use std::collections::{BTreeMap, BTreeSet};

fn select(css: &str) -> Selector {
    Selector::parse(css).expect("static selector")
}
fn text(el: ElementRef<'_>) -> String {
    el.text().collect::<String>().trim().to_string()
}
fn fields(body: &str) -> BTreeMap<String, String> {
    let doc = Html::parse_document(body);
    let mut data = BTreeMap::new();
    for row in doc.select(&select("tr")) {
        let cells = row.select(&select("th,td")).map(text).collect::<Vec<_>>();
        for pair in cells.as_chunks::<2>().0 {
            if !pair[1].is_empty() && !pair[1].starts_with("--") {
                data.insert(
                    pair[0].trim_end_matches(['：', ':']).to_string(),
                    pair[1].clone(),
                );
            }
        }
    }
    data
}
fn qty(raw: &str) -> Option<f64> {
    let s = raw.replace(',', "");
    let val = s
        .split(|c: char| !c.is_ascii_digit() && c != '.')
        .find(|s| !s.is_empty())
        .and_then(number)?;
    if raw.trim().starts_with('-') {
        return None;
    }
    Some(
        val * if s.contains('亿') {
            1e8
        } else if s.contains('万') {
            1e4
        } else {
            1.
        },
    )
}
fn rate(body: &str, label: &str) -> Option<f64> {
    let tail = body.split_once(label)?.1;
    let raw = tail.split_once("<table")?.1.split_once("</table>")?.0;
    let html = Html::parse_fragment(&format!("<table{raw}</table>"));
    let mut rates = html
        .select(&select("strike,td"))
        .filter_map(|e| {
            let t = e.text().next()?.trim().strip_suffix('%')?;
            number(t).filter(|n| (0.0..=100.).contains(n))
        })
        .collect::<Vec<_>>();
    if rates.is_empty() {
        None
    } else {
        Some(rates.remove(0))
    }
}
fn holdings(raw: &str, day: NaiveDate) -> Result<Value> {
    let fragment = raw
        .split_once("content")
        .and_then(|x| x.1.split_once(':'))
        .and_then(|x| x.1.split_once("arryear"))
        .ok_or(Fault::Invalid)?
        .0
        .replace("\\\"", "\"");
    let doc = Html::parse_fragment(&fragment);
    let header = fragment.split_once("<table").ok_or(Fault::Invalid)?.0;
    let heading = Html::parse_fragment(header)
        .root_element()
        .text()
        .collect::<String>();

    let periods: BTreeSet<_> = heading
        .split('年')
        .zip(heading.split('年').skip(1))
        .filter_map(|(y, r)| {
            let yr = y.get(y.len().checked_sub(4)?..)?.parse::<i32>().ok()?;
            let quarter = r.chars().next()?.to_digit(10)?;
            (r.chars().skip(1).take(2).collect::<String>() == "季度" && (1..=4).contains(&quarter))
                .then_some((yr, quarter))
        })
        .collect();
    if periods.len() != 1 {
        return Err(Fault::Unverified);
    }
    let &(year, q) = periods.first().ok_or(Fault::Unverified)?;
    // A quarter is a cross-check only. Never manufacture a date from its label.
    let mut explicit = BTreeSet::new();
    for marker in [
        "截止至",
        "截至日期",
        "报告期末",
        "报告日期",
        "持仓截止日",
        "截止日期",
    ] {
        for tail in heading.split(marker).skip(1) {
            let t = tail.trim_start_matches(|c: char| c.is_whitespace() || matches!(c, ':' | '：'));
            let raw: String = t
                .chars()
                .take_while(|c| c.is_ascii_digit() || matches!(c, '-' | '年' | '月' | '日'))
                .collect();
            let exact = NaiveDate::parse_from_str(&raw, "%Y-%m-%d")
                .or_else(|_| NaiveDate::parse_from_str(&raw, "%Y年%m月%d日"))
                .map_err(|_| Fault::Unverified)?;
            explicit.insert(exact);
        }
    }
    if explicit.len() != 1 {
        return Err(Fault::Unverified);
    }
    let date = *explicit.first().ok_or(Fault::Unverified)?;
    if date.year() != year
        || date.month() != q * 3
        || !matches!(
            (date.month(), date.day()),
            (3, 31) | (6, 30) | (9, 30) | (12, 31)
        )
    {
        return Err(Fault::Unverified);
    }
    if date > day || (day - date).num_days() > 200 {
        return Err(Fault::Stale);
    }
    let table = doc.select(&select("table")).next().ok_or(Fault::Invalid)?;
    let mut items = vec![];
    let mut seen = BTreeSet::new();
    let mut total = 0.;
    for row in table.select(&select("tr")) {
        let td = row.select(&select("td")).map(text).collect::<Vec<_>>();
        if td.is_empty() {
            continue;
        }
        if td.len() < 7 || !valid(&td[1]) || td[2].is_empty() || !seen.insert(td[1].clone()) {
            return Err(Fault::Invalid);
        }
        let pct = td[6]
            .strip_suffix('%')
            .and_then(number)
            .filter(|n| *n > 0. && *n <= 100.)
            .ok_or(Fault::Invalid)?;
        total += pct;
        items.push(
            json!({"rank":items.len()+1,"code":td[1],"name":td[2],"pct":pct,
            "shares":td.get(7).and_then(|s|number(&s.replace(',',""))).filter(|n|*n>=0.)}),
        );
        if items.len() == 10 {
            break;
        }
    }
    if items.is_empty() || total > 100.05 {
        return Err(Fault::Invalid);
    }
    Ok(json!({"quarter":format!("{year}Q{q}"),"report_date":date,"holdings":items}))
}
pub(crate) fn parse(job: Job, body: &str, day: NaiveDate) -> Result<Value> {
    if job == Job::Holdings {
        return holdings(body, day);
    }
    let f = fields(body);
    match job {
        Job::Info => {
            let name = f
                .get("基金全称")
                .filter(|s| !s.contains("货币") && s.chars().count() <= 100)
                .ok_or(Fault::Invalid)?;
            let raw = f
                .get("基金类型")
                .filter(|s| !s.contains("货币"))
                .ok_or(Fault::Invalid)?
                .to_uppercase();
            let kind = if raw.contains("QDII") {
                "QDII"
            } else if raw.contains("ETF") {
                "ETF"
            } else if raw.contains("LOF") || raw.contains("上市开放式") {
                "LOF"
            } else {
                &raw
            };
            let index = f
                .get("跟踪标的")
                .filter(|s| !s.contains("无跟踪") && s.chars().count() <= 200);
            let aum = f.get("净资产规模").and_then(|s| qty(s)).map(|v| v / 1e8);
            let listing = f
                .get("成立日期/规模")
                .and_then(|s| s.split_once('日'))
                .and_then(|(s, _)| NaiveDate::parse_from_str(s, "%Y年%m月%d").ok())
                .filter(|d| *d <= day);
            Ok(
                json!({"name":name,"fund_type":kind.chars().take(20).collect::<String>(),"index_code":index,"aum":aum,"listing_date":listing}),
            )
        }
        Job::Fee => {
            let purchase = rate(body, "申购费率");
            let redemption = rate(body, "赎回费率");
            let cap = f.get("日累计申购限额");
            let amount = cap.and_then(|s| qty(s));
            let known = amount.is_some() || cap.is_some_and(|s| s.contains("无限"));
            if purchase.is_none() && redemption.is_none() && !known {
                return Err(Fault::Invalid);
            }
            Ok(
                json!({"purchase_fee_rate":purchase,"redemption_fee_rate":redemption,"purchase_limit":amount.filter(|n|*n<1e9),"has_limit":known}),
            )
        }
        _ => Err(Fault::Invalid),
    }
}
