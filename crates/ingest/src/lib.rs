//! Offline, bounded replay of decoded vendor responses.
use chrono::{DateTime, FixedOffset, NaiveDate, NaiveDateTime, Timelike};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::collections::{BTreeMap, BTreeSet};
pub mod maintenance;
pub mod peer;
mod profiles;
mod remote;
pub mod store;
mod vendor;

#[derive(Deserialize, Clone)]
#[serde(deny_unknown_fields)]
pub struct Frame {
    pub at: DateTime<FixedOffset>,
    #[serde(skip)]
    pub trading_days: BTreeSet<NaiveDate>,
    #[serde(skip)]
    pub codes: BTreeSet<String>,
    pub quotes: Vec<String>,
    pub nav: BTreeMap<String, Value>,
    pub bars: Value,
}
#[derive(Debug, Serialize, Clone, PartialEq)]
pub struct Point {
    pub kind: &'static str,
    pub code: String,
    pub day: NaiveDate,
    pub observed: NaiveDateTime,
    pub data: Value,
}
#[derive(Debug, Default)]
pub struct Batch {
    pub points: Vec<Point>,
    pub rejected: usize,
    pub failed: Vec<&'static str>,
}
fn valid(code: &str) -> bool {
    code.len() == 6 && code.bytes().all(|b| b.is_ascii_digit())
}
fn number(s: &str) -> Option<f64> {
    s.trim()
        .parse::<f64>()
        .ok()
        .filter(|v| v.is_finite() && v.abs() < 1e14)
}
fn price(s: &str) -> Option<f64> {
    number(s).filter(|p| (0.0001..1e8).contains(p))
}
fn lots(s: &str) -> Option<i64> {
    number(s)
        .filter(|v| *v >= 0. && v.fract() == 0.)
        .map(|v| v as i64)
}
fn amount(v: f64) -> Option<f64> {
    let cents = (v * 100.).round();
    (0.0..1e16).contains(&cents).then_some(cents / 100.)
}
fn text(v: &Value) -> Option<String> {
    match v {
        Value::String(s) => Some(s.clone()),
        Value::Number(n) => Some(n.to_string()),
        _ => None,
    }
}
fn status(v: &Value, buy: bool) -> &'static str {
    let s = v.as_str().unwrap_or("");
    if s.contains("暂停") {
        "suspended"
    } else if buy && s.contains("限制大额") {
        "restricted"
    } else if s.contains("开放") {
        "open"
    } else {
        "unknown"
    }
}
fn quote(line: &str, now: NaiveDateTime) -> Option<Point> {
    let (symbol, body) = line.trim().strip_prefix("v_")?.split_once('=')?;
    let f: Vec<_> = body
        .trim_end_matches(';')
        .strip_prefix('"')?
        .strip_suffix('"')?
        .split('~')
        .collect();
    if f.len() < 33 || !valid(f[2]) || f[1].trim().is_empty() {
        return None;
    }
    let market = match symbol.strip_suffix(f[2])? {
        "sh" => "SH",
        "sz" => "SZ",
        _ => return None,
    };
    let observed = NaiveDateTime::parse_from_str(f[30], "%Y%m%d%H%M%S").ok()?;
    if observed.date() != now.date() || observed > now {
        return None;
    }
    let p = price(f[3])?;
    let volume = lots(f[6])?;
    let opt = |i: usize| f.get(i).and_then(|s| number(s));
    let (amt, estimated) = match f.get(37).copied().unwrap_or("") {
        "" | "-" | "--" => (amount(p * volume as f64 * 100.)?, true),
        s => (amount(number(s)? * 10000.)?, false),
    };
    Some(Point {
        kind: "qt",
        code: f[2].into(),
        day: observed.date(),
        observed,
        data: json!({
            "suspension_status":if volume>0 {"trading"}else{"suspended"},"market":market,"price":p,"name":f[1],"volume":volume,"amount":amt,"estimated":estimated,
            "prev_close":price(f[4]),"change_pct":opt(32),"turnover_rate":opt(38),"amplitude":opt(43),
            "float_market_cap":opt(44),"total_market_cap":opt(45),"limit_up":opt(47),"limit_down":opt(48),"volume_ratio":opt(49)
        }),
    })
}
fn nav_point(code: &str, row: &Value, observed: NaiveDateTime) -> Option<Point> {
    let day = row["FSRQ"].as_str()?.parse().ok()?;
    if day > observed.date() {
        return None;
    }
    let nav = price(&text(&row["DWJZ"])?)?;
    Some(Point {
        kind: "lsjz",
        code: code.into(),
        day,
        observed,
        data: json!({
            "nav":nav,"purchase_status":status(&row["SGZT"],true),"redeem_status":status(&row["SHZT"],false),
            "nav_change_pct":text(&row["RZZL"]).and_then(|s|number(&s))
        }),
    })
}
fn bar(code: &str, row: &Value, observed: NaiveDateTime) -> Option<Point> {
    let day = row[0].as_str()?.parse().ok()?;
    if day > observed.date() || (day == observed.date() && observed.hour() < 15) {
        return None;
    }
    let get = |i: usize| price(&text(&row[i])?);
    let (open, close, high, low) = (get(1)?, get(2)?, get(3)?, get(4)?);
    if low > open.min(close) || high < open.max(close) {
        return None;
    }
    let volume = lots(&text(&row[5])?)?;
    let amt = amount(close * volume as f64 * 100.)?;
    Some(Point {
        kind: "day",
        code: code.into(),
        day,
        observed,
        data: json!({
            "open":open,"close":close,"high":high,"low":low,"volume":volume,"amount":amt,"estimated":true
        }),
    })
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Deserialize)]
#[serde(rename_all = "snake_case")]
pub(crate) enum Job {
    Quote,
    Nav,
    Bar,
    Archive,
    Info,
    Fee,
    Holdings,
    Estimate,
}
impl Job {
    pub(crate) fn name(self) -> &'static str {
        match self {
            Self::Quote => "qt",
            Self::Nav => "lsjz",
            Self::Bar => "day",
            Self::Archive => "daily_save",
            Self::Info => "info",
            Self::Fee => "fee",
            Self::Holdings => "holdings",
            Self::Estimate => "estimate",
        }
    }
}
impl Frame {
    pub fn beijing(&self) -> NaiveDateTime {
        self.at
            .with_timezone(&FixedOffset::east_opt(8 * 3600).unwrap())
            .naive_local()
    }
    /// Replay one clock slot. Repeated slots are safe at the storage boundary.
    pub fn collect(&self) -> Batch {
        self.collect_for(None)
    }
    fn collect_for(&self, job: Option<Job>) -> Batch {
        let now = self.beijing();
        let mut minute = now.hour() * 60 + now.minute();
        if job.is_some() {
            minute -= minute % 5;
        }
        let trading = self.trading_days.contains(&now.date());
        let mut batch = Batch::default();
        if self.codes.is_empty() || !self.codes.iter().all(|c| valid(c)) {
            batch.failed.push("universe");
            return batch;
        }
        if job.is_none_or(|j| j == Job::Quote) && trading && minute.is_multiple_of(5) {
            batch.merge("qt", self.quotes.iter().map(|s| quote(s, now)), self);
        }
        if job.is_none_or(|j| j == Job::Nav) && minute.is_multiple_of(120) {
            let rows = self.codes.iter().flat_map(|code| {
                let response = self.nav.get(code).unwrap_or(&Value::Null);
                let rows = response["Data"]["LSJZList"]
                    .as_array()
                    .filter(|r| response["ErrCode"] == 0 && !r.is_empty());
                rows.into_iter()
                    .flatten()
                    .take(1)
                    .map(move |v| nav_point(code, v, now))
            });
            batch.merge("lsjz", rows, self);
        }
        if job.is_none_or(|j| j == Job::Bar) && trading && minute == 20 * 60 + 30 {
            let rows = self.bars["data"]
                .as_object()
                .filter(|_| self.bars["code"] == 0)
                .into_iter()
                .flatten()
                .flat_map(|(symbol, v)| {
                    let code = symbol
                        .strip_prefix("sh")
                        .or_else(|| symbol.strip_prefix("sz"))
                        .unwrap_or("");
                    v["day"]
                        .as_array()
                        .into_iter()
                        .flatten()
                        .rev()
                        .take(10)
                        .map(move |v| {
                            bar(code, v, now).filter(|p| self.trading_days.contains(&p.day))
                        })
                });
            batch.merge("day", rows, self);
        }
        batch
    }
}
impl Batch {
    fn merge(
        &mut self,
        kind: &'static str,
        rows: impl Iterator<Item = Option<Point>>,
        frame: &Frame,
    ) {
        let mut kept: BTreeMap<_, Point> = BTreeMap::new();
        for row in rows {
            let Some(p) = row.filter(|p| frame.codes.contains(&p.code)) else {
                self.rejected += 1;
                continue;
            };
            let key = (p.code.clone(), p.day);
            if let Some(old) = kept.get(&key) {
                if old.observed >= p.observed {
                    continue;
                }
            }
            kept.insert(key, p);
        }
        let count = kept.keys().map(|(c, _)| c).collect::<BTreeSet<_>>().len();
        if count == 0 || (kind == "qt" && count * 5 < frame.codes.len() * 4) {
            self.rejected += kept.len();
            self.failed.push(kind);
        } else {
            if count < frame.codes.len() {
                self.failed.push(kind)
            }
            self.points.extend(kept.into_values());
        }
    }
}
mod estimate;
#[cfg(test)]
mod mock;
pub mod worker;
