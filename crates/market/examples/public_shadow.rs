//! Two anonymous public list responses in, counts only out. No transport.
//! Prices and rates are projected at deserialization; names and unknown fields
//! are skipped. Never print input, diagnostic excerpts, or per-fund identifiers.
use chrono::{DateTime, NaiveDate};
use jkc_market::math::{displayed_premium, premium, purchase_allowed};
use serde::{Deserialize, Deserializer};
use serde_json::{json, Value};
use std::{
    collections::{BTreeMap, HashSet},
    io::{self, Read},
    process::ExitCode,
};
const MAX: usize = 12 * 1024 * 1024;
const CAP: usize = 3000;
type Check<T> = Result<T, &'static str>;

// A missing key differs from an explicit JSON null (especially for fees).
fn required<'de, D: Deserializer<'de>, T: Deserialize<'de>>(d: D) -> Result<Option<T>, D::Error> {
    Option::<T>::deserialize(d)
}
fn present<'de, D: Deserializer<'de>, T: Deserialize<'de>>(
    d: D,
) -> Result<Option<Option<T>>, D::Error> {
    required(d).map(Some)
}
#[derive(Deserialize)]
struct Meta {
    page: usize,
    size: usize,
    total: usize,
    total_pages: usize,
    data_timestamp: String,
    data_type: String,
    latest_trading_date: NaiveDate,
    #[serde(deserialize_with = "required")]
    realtime_available: Option<bool>,
}
#[derive(Deserialize)]
struct Row {
    code: String,
    #[serde(deserialize_with = "required")]
    close: Option<f64>,
    #[serde(deserialize_with = "required")]
    price: Option<f64>,
    #[serde(deserialize_with = "required")]
    nav: Option<f64>,
    #[serde(deserialize_with = "required")]
    premium_rate: Option<f64>,
    #[serde(deserialize_with = "required")]
    trade_date: Option<NaiveDate>,
    #[serde(deserialize_with = "required")]
    nav_date: Option<NaiveDate>,
    is_suspended: bool,
    #[serde(deserialize_with = "required")]
    purchase_status: Option<String>,
    #[serde(deserialize_with = "required")]
    can_purchase: Option<bool>,
    realtime_price: Option<f64>,
    #[serde(default, deserialize_with = "present")]
    purchase_fee_rate: Option<Option<f64>>,
    #[serde(default, deserialize_with = "present")]
    redemption_fee_rate: Option<Option<f64>>,
    #[serde(default, deserialize_with = "present")]
    fetched_at: Option<Option<String>>,
}
#[derive(Deserialize)]
struct List {
    code: i32,
    meta: Meta,
    data: Vec<Row>,
}
#[derive(Deserialize)]
struct Input {
    etf: Option<List>,
    lof: Option<List>,
    code: Option<i32>,
    meta: Option<Meta>,
    data: Option<Vec<Row>>,
}
fn parse(bytes: &[u8]) -> Check<(List, List)> {
    if bytes.len() > MAX {
        return Err("capacity");
    }
    let mut stream = serde_json::Deserializer::from_slice(bytes).into_iter::<Input>();
    let read =
        |x: Option<serde_json::Result<Input>>| x.and_then(Result::ok).ok_or("invalid_schema");
    let first = read(stream.next())?;
    let single = |i: Input| {
        if i.etf.is_some() || i.lof.is_some() {
            return Err("ambiguous");
        }
        Ok(List {
            code: i.code.ok_or("missing_code")?,
            meta: i.meta.ok_or("missing_meta")?,
            data: i.data.ok_or("missing_rows")?,
        })
    };
    let pair = if first.etf.is_some() || first.lof.is_some() {
        if first.code.is_some() || first.data.is_some() || first.meta.is_some() {
            return Err("ambiguous");
        }
        (
            first.etf.ok_or("missing_etf")?,
            first.lof.ok_or("missing_lof")?,
        )
    } else {
        (single(first)?, single(read(stream.next())?)?)
    };
    if stream.next().is_some() {
        return Err("trailing_input");
    }
    Ok(pair)
}
#[derive(Default, serde::Serialize)]
struct Fees {
    not_exposed: usize,
    explicit_null: usize,
    invalid: usize,
    reported: usize,
}
impl Fees {
    fn add(&mut self, rate: Option<Option<f64>>) {
        match rate {
            None => self.not_exposed += 1,
            Some(None) => self.explicit_null += 1,
            Some(Some(x)) if x < 0. => self.invalid += 1,
            Some(Some(_)) => self.reported += 1,
        }
    }
}
#[derive(Default, serde::Serialize)]
struct Counts {
    returned: usize,
    missing_premium: usize,
    suspended: usize,
    purchase_blocked: usize,
    hidden_no_premium: usize,
    hidden_suspended_next: usize,
    hidden_purchase_last: usize,
    legacy_visible: usize,
    visible_zero: usize,
    projected_visible: usize,
    visibility_changes: usize,
    can_purchase_disagreements: usize,
    unknown_purchase: usize,
    price_close_mismatch: usize,
    missing_price: usize,
    missing_close: usize,
    invalid_price: usize,
    nonpositive_priced_after_null: usize,
    zero_close_positive_nav_negative_hundred: usize,
    invalid_price_legacy_visible: usize,
    missing_nav: usize,
    nonpositive_nav: usize,
    premium_comparable: usize,
    premium_mismatch: usize,
    rounded_zero: usize,
    rounding_to_zero: usize,
    missing_spread_recomputed: usize,
    reported_spread_without_basis: usize,
    missing_trade_date: usize,
    stale_trade_date: usize,
    future_trade_date: usize,
    missing_nav_date: usize,
    nav_before_trade: usize,
    nav_after_trade: usize,
    nav_after_latest: usize,
    purchase_fee: Fees,
    redemption_fee: Fees,
    fee_timestamp_not_exposed: usize,
    fee_timestamp_null: usize,
}
#[derive(Default, serde::Serialize)]
struct Order {
    comparable_rows: usize,
    display_increases: usize,
    display_tied_neighbors: usize,
    projected_four_place_increases: usize,
    projected_four_place_ties: usize,
    projected_tie_code_reversals: usize,
    projected_rank_changes: usize,
    projected_page_changes_50: usize,
    projected_first_50_replacements: usize,
}
fn order(keys: &[(&str, f64, f64)]) -> Order {
    let mut out = Order {
        comparable_rows: keys.len(),
        ..Default::default()
    };
    for p in keys.windows(2) {
        let [a, b] = [p[0], p[1]];
        out.display_increases += usize::from(a.1 < b.1);
        out.display_tied_neighbors += usize::from(a.1 == b.1);
        out.projected_four_place_increases += usize::from(a.2 < b.2);
        out.projected_four_place_ties += usize::from(a.2 == b.2);
        out.projected_tie_code_reversals += usize::from(a.2 == b.2 && a.0 > b.0);
    }
    let mut ranked: Vec<_> = keys.iter().enumerate().collect();
    // +0 and -0 are the same rate. Inputs are bounded finite numbers.
    ranked.sort_unstable_by(|(_, a), (_, b)| {
        b.2.partial_cmp(&a.2)
            .unwrap_or(std::cmp::Ordering::Equal)
            .then(a.0.cmp(b.0))
    });
    for (new, (old, _)) in ranked.iter().enumerate() {
        out.projected_rank_changes += usize::from(*old != new);
        out.projected_page_changes_50 += usize::from(*old / 50 != new / 50);
        out.projected_first_50_replacements += usize::from(*old >= 50 && new < 50);
    }
    out
}
fn board(list: &List, legacy_cap: usize) -> Check<Value> {
    let m = &list.meta;
    if list.code != 0
        || m.page != 1
        || m.total_pages != 1
        || m.total == 0
        || m.total != list.data.len()
        || m.total > m.size
        || m.size > CAP
    {
        return Err("incomplete_page");
    }
    if m.data_type != "closing" || m.realtime_available == Some(true) {
        return Err("not_closing");
    }
    let mut c = Counts::default();
    let mut seen = HashSet::new();
    let mut keys = Vec::new();
    let mut global = Vec::new();
    let mut last_rate = None;
    let mut display_increases = 0usize;
    let mut priced_after_null = 0usize;
    for r in &list.data {
        if r.code.len() != 6 || !r.code.bytes().all(|b| b.is_ascii_digit()) || !seen.insert(&r.code)
        {
            return Err("invalid_or_duplicate_code");
        }
        if r.realtime_price.is_some() {
            return Err("live_overlay");
        }
        if [r.price, r.close, r.nav, r.premium_rate]
            .into_iter()
            .flatten()
            .any(|v| v.abs() >= 1e9 || (v != 0. && v.abs() < 1e-8))
        {
            return Err("numeric_range");
        }
        c.returned += 1;
        let blocked = r.purchase_status.as_deref() == Some("suspended");
        c.suspended += usize::from(r.is_suspended);
        c.purchase_blocked += usize::from(blocked);
        c.missing_premium += usize::from(r.premium_rate.is_none());
        if let Some(rate) = r.premium_rate {
            display_increases += usize::from(last_rate.is_some_and(|prev| prev < rate));
            priced_after_null += usize::from(c.missing_premium > 0);
            last_rate = Some(rate);
        }
        let old = if r.premium_rate.is_none() {
            c.hidden_no_premium += 1;
            false
        } else if r.is_suspended {
            c.hidden_suspended_next += 1;
            false
        } else if r.can_purchase == Some(false) {
            c.hidden_purchase_last += 1;
            false
        } else {
            c.legacy_visible += 1;
            c.visible_zero += usize::from(r.premium_rate == Some(0.));
            true
        };
        let allowed = purchase_allowed(r.purchase_status.as_deref());
        c.unknown_purchase += usize::from(allowed.is_none());
        c.can_purchase_disagreements += usize::from(r.can_purchase != allowed);
        let display = displayed_premium(r.close, r.nav);
        // Observe the original response first. Only the projected side drops
        // rates derived from zero/negative prices or a missing confirmation.
        let new = !r.is_suspended && !blocked && display.is_some();
        c.projected_visible += usize::from(new);
        c.visibility_changes += usize::from(old != new);
        c.price_close_mismatch += usize::from(r.price != r.close);
        c.missing_price += usize::from(r.price.is_none());
        c.missing_close += usize::from(r.close.is_none());
        let invalid = r.price.is_some_and(|x| x <= 0.) || r.close.is_some_and(|x| x <= 0.);
        c.invalid_price += usize::from(invalid);
        c.invalid_price_legacy_visible += usize::from(invalid && old);
        c.nonpositive_priced_after_null +=
            usize::from(invalid && c.missing_premium > 0 && r.premium_rate.is_some());
        c.zero_close_positive_nav_negative_hundred += usize::from(
            r.price == Some(0.)
                && r.close == Some(0.)
                && r.nav.is_some_and(|x| x > 0.)
                && r.premium_rate == Some(-100.),
        );
        c.missing_nav += usize::from(r.nav.is_none());
        c.nonpositive_nav += usize::from(r.nav.is_some_and(|v| v <= 0.));
        match (r.premium_rate, display, premium(r.close, r.nav)) {
            (Some(old_rate), Some(new_rate), Some(four))
                if r.price == r.close && r.close.is_some_and(|x| x > 0.) =>
            {
                c.premium_comparable += 1;
                c.premium_mismatch += usize::from(old_rate != new_rate);
                c.rounded_zero += usize::from(new_rate == 0.);
                c.rounding_to_zero += usize::from(new_rate == 0. && four != 0.);
                global.push((r.code.as_str(), old_rate, four));
                if old && new {
                    keys.push((r.code.as_str(), old_rate, four));
                }
            }
            (None, Some(_), _) => c.missing_spread_recomputed += 1,
            (Some(_), None, _) => c.reported_spread_without_basis += 1,
            _ => (),
        }
        match r.trade_date {
            None => c.missing_trade_date += 1,
            Some(d) if d < m.latest_trading_date => c.stale_trade_date += 1,
            Some(d) if d > m.latest_trading_date => c.future_trade_date += 1,
            _ => (),
        }
        c.missing_nav_date += usize::from(r.nav_date.is_none());
        c.nav_after_latest += usize::from(r.nav_date.is_some_and(|d| d > m.latest_trading_date));
        if let (Some(nav), Some(day)) = (r.nav_date, r.trade_date) {
            c.nav_before_trade += usize::from(nav < day);
            c.nav_after_trade += usize::from(nav > day);
        }
        c.purchase_fee.add(r.purchase_fee_rate);
        c.redemption_fee.add(r.redemption_fee_rate);
        match &r.fetched_at {
            None => c.fee_timestamp_not_exposed += 1,
            Some(None) => c.fee_timestamp_null += 1,
            _ => (),
        }
    }
    let ranking = order(&keys);
    let differences = c.visibility_changes > 0
        || c.can_purchase_disagreements > 0
        || c.price_close_mismatch > 0
        || c.premium_mismatch > 0
        || c.future_trade_date > 0
        || c.nav_after_latest > 0
        || c.invalid_price > 0
        || ranking.display_increases > 0
        || display_increases > 0
        || priced_after_null > 0;

    Ok(
        json!({"differences":differences,"realtime_flag_missing":m.realtime_available.is_none(),"meta_total":m.total,"counts":c,"order":ranking,
            "global_display_increases":display_increases,"global_priced_after_null":priced_after_null,
            "global_projection":order(&global),
            "same_price_comparison":if c.premium_comparable==0{"unavailable"}else if c.premium_mismatch>0{"different"}else if c.premium_comparable<m.total{"partial"}else{"equal_on_projection"},
            "order_coverage":if keys.len()<2{"unavailable"}else if keys.len()!=c.legacy_visible||keys.len()!=c.projected_visible{"subset_only"}else{"visible_projection"},
            "legacy_page_cap_exceeded":m.total>legacy_cap
        }),
    )
}

fn compare(bytes: &[u8]) -> Check<Value> {
    let (etf, lof) = parse(bytes)?;
    let a = board(&etf, 2400)?;
    let b = board(&lof, 600)?;
    let time = |m: &Meta| DateTime::parse_from_rfc3339(&m.data_timestamp).map_err(|_| "timestamp");
    let span = (time(&etf.meta)? - time(&lof.meta)?)
        .num_milliseconds()
        .unsigned_abs();
    let mut overlap = 0usize;
    let mut conflicting = 0usize;
    let index: BTreeMap<_, _> = etf.data.iter().map(|v| (&v.code, v)).collect();
    for row in &lof.data {
        if let Some(other) = index.get(&row.code) {
            overlap += 1;
            if row.trade_date != other.trade_date
                || row.nav_date != other.nav_date
                || row.price != other.price
                || row.close != other.close
                || row.nav != other.nav
                || row.premium_rate != other.premium_rate
                || row.purchase_status != other.purchase_status
                || row.can_purchase != other.can_purchase
                || row.is_suspended != other.is_suspended
            {
                conflicting += 1;
            }
        }
    }
    let day = etf.meta.latest_trading_date;
    let aligned = day == lof.meta.latest_trading_date && span <= 300_000 && conflicting == 0;
    let status = if !aligned {
        "batch_drift"
    } else if a["differences"] == true || b["differences"] == true {
        "differences"
    } else {
        "projection_only"
    };
    Ok(json!({"version":1,"status":status,
        "etf":a,"lof":b,"latest_trading_dates":[day,lof.meta.latest_trading_date],
        "response_skew_ms":span,"overlap":overlap,"overlap_conflicts":conflicting,
        "unique_funds":etf.data.len()+lof.data.len()-overlap,
        "unverified":["atomic_snapshot","board_membership","legacy_amount_page","exact_fee_rows","stored_four_place_sort","fee_source",
            "daily_history","actual_new_database","live_quotes","estimate_origin"]}))
}
fn run() -> Check<Value> {
    let mut args = std::env::args_os().skip(1);
    if args.next().as_deref() != Some(std::ffi::OsStr::new("--stdin")) || args.next().is_some() {
        return Err("usage");
    }
    let mut data = Vec::new();
    io::stdin()
        .lock()
        .take((MAX + 1) as u64)
        .read_to_end(&mut data)
        .map_err(|_| "input")?;
    compare(&data)
}
fn main() -> ExitCode {
    match run() {
        Ok(report) => {
            let difference = report["status"] != "projection_only";
            println!("{report}");
            if difference {
                ExitCode::from(3)
            } else {
                ExitCode::SUCCESS
            }
        }
        Err(reason) => {
            println!("{}", json!({"status":"rejected","reason":reason}));
            ExitCode::from(2)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn fixture(n: usize) -> Value {
        let rows: Vec<_> = (1..=n)
            .map(|i| {
                json!({
                    "code":format!("{i:06}"),"price":1.0,"close":1.0,"nav":1.0,"premium_rate":0,
                    "trade_date":"2025-01-06","nav_date":"2025-01-06","can_purchase":null,
                    "purchase_status":null,"is_suspended":false,"name":"excluded-synthetic-label"
                })
            })
            .collect();
        json!({"code":0,"message":"excluded","data":rows,"meta":{
            "page":1,"size":3000,"total_pages":1,"total":n,"data_type":"closing",
            "latest_trading_date":"2025-01-06","realtime_available":false,
            "data_timestamp":"2025-01-06T17:00:00+08:00"
        }})
    }
    fn run_pair(a: &Value, b: &Value) -> Check<Value> {
        compare(format!("{a}\n{b}").as_bytes())
    }
    #[test]
    fn overlap_null_and_fee_coverage() {
        let mut a = fixture(6);
        let rows = &mut a["data"];
        rows[1]["is_suspended"] = json!(true);
        for i in [1, 2, 3] {
            rows[i]["purchase_status"] = json!("suspended");
            rows[i]["can_purchase"] = json!(false);
        }
        for k in [
            "premium_rate",
            "nav",
            "trade_date",
            "close",
            "price",
            "nav_date",
        ] {
            rows[3][k] = Value::Null;
        }
        rows[0]["purchase_fee_rate"] = Value::Null;
        rows[1]["purchase_fee_rate"] = json!(0);
        rows[2]["purchase_fee_rate"] = json!(-1);
        rows[4]["fetched_at"] = json!("2025-01-06 12:30");
        rows[4]["nav_date"] = json!("2025-01-03");
        rows[5]["purchase_status"] = json!("restricted");
        rows[5]["can_purchase"] = json!(true);
        rows.as_array_mut().unwrap()[3..].rotate_left(1);
        let b = fixture(1);
        let out = run_pair(&a, &b).unwrap();
        assert_eq!(out["status"], "projection_only");
        assert_eq!(out["overlap"], 1);
        assert_eq!(out["unique_funds"], 6);
        let counts = &out["etf"]["counts"];
        for k in [
            "legacy_visible",
            "projected_visible",
            "visible_zero",
            "purchase_blocked",
        ] {
            assert_eq!(counts[k], 3)
        }
        for k in [
            "hidden_no_premium",
            "hidden_suspended_next",
            "hidden_purchase_last",
            "missing_trade_date",
            "missing_nav",
            "nav_before_trade",
        ] {
            assert_eq!(counts[k], 1)
        }
        assert_eq!(
            counts["purchase_fee"],
            json!({"reported":1,"explicit_null":1,"invalid":1,"not_exposed":3})
        );
        assert_eq!(counts["redemption_fee"]["not_exposed"], 6);
        assert_eq!(out["etf"]["same_price_comparison"], "partial");
        assert_eq!(
            out,
            compare(json!({"etf":a,"lof":b}).to_string().as_bytes()).unwrap()
        );
        let text = out.to_string();
        assert!(!text.contains("excluded") && !text.contains("000001"));
    }
    #[test]
    fn rank_across_pages_and_rounding() {
        let mut a = fixture(101);
        let r = &mut a["data"][100];
        r["price"] = json!(129);
        r["close"] = json!(129);
        r["nav"] = json!(128);
        r["premium_rate"] = json!(0.78);
        let out = run_pair(&a, &fixture(1)).unwrap();
        assert_eq!(out["status"], "differences");
        let order = &out["etf"]["order"];
        assert_eq!(order["display_increases"], 1);
        assert_eq!(order["projected_first_50_replacements"], 1);
        assert_eq!(order["projected_page_changes_50"], 3);
        assert_eq!(out["etf"]["counts"]["premium_mismatch"], 0);
        a["data"][100]["premium_rate"] = json!(0.79);
        let changed = run_pair(&a, &fixture(1)).unwrap();
        assert_eq!(changed["etf"]["counts"]["premium_mismatch"], 1);
        let mut tied = fixture(3);
        tied["data"].as_array_mut().unwrap().swap(1, 2);
        let check = run_pair(&tied, &fixture(1)).unwrap();
        assert_eq!(check["etf"]["order"]["projected_tie_code_reversals"], 1);
        assert_eq!(check["etf"]["order"]["display_increases"], 0);
    }
    #[test]
    fn zero_after_null_is_still_a_difference() {
        let mut a = fixture(3);
        for k in [
            "price",
            "close",
            "nav",
            "premium_rate",
            "trade_date",
            "nav_date",
        ] {
            a["data"][1][k] = Value::Null;
        }
        let row = &mut a["data"][2];
        row["price"] = json!(0);
        row["close"] = json!(0);
        row["premium_rate"] = json!(-100);
        row["purchase_status"] = json!("suspended");
        row["can_purchase"] = json!(false);
        let out = run_pair(&a, &fixture(1)).unwrap();
        let b = &out["etf"];
        assert_eq!(out["status"], "differences");
        assert_eq!(b["global_priced_after_null"], 1);
        for key in [
            "legacy_visible",
            "projected_visible",
            "visible_zero",
            "invalid_price",
            "zero_close_positive_nav_negative_hundred",
            "nonpositive_priced_after_null",
        ] {
            assert_eq!(b["counts"][key], 1, "{key}");
        }
        assert_eq!(b["counts"]["invalid_price_legacy_visible"], 0);
        a["data"][2]["purchase_status"] = json!("open");
        a["data"][2]["can_purchase"] = json!(true);
        let open = run_pair(&a, &fixture(1)).unwrap();
        assert_eq!(open["etf"]["counts"]["visibility_changes"], 1);
        assert_eq!(open["etf"]["counts"]["invalid_price_legacy_visible"], 1);
    }
    #[test]
    fn cannot_turn_incomplete_data_into_success() {
        let a = fixture(2);
        let mut b = fixture(3);
        b["data"][2]["premium_rate"] = Value::Null;
        let out = run_pair(&a, &b).unwrap();
        assert_eq!(out["lof"]["counts"]["visibility_changes"], 1);
        assert_eq!(out["lof"]["counts"]["missing_spread_recomputed"], 1);
        b["meta"]["latest_trading_date"] = json!("2025-01-07");
        assert_eq!(run_pair(&a, &b).unwrap()["status"], "batch_drift");
        b = fixture(2);
        b["meta"]["data_timestamp"] = json!("2025-01-06T17:05:01+08:00");
        assert_eq!(run_pair(&a, &b).unwrap()["status"], "batch_drift");
        b = fixture(1);
        b["data"][0]["nav"] = Value::Null;
        let drift = run_pair(&a, &b).unwrap();
        assert_eq!(drift["overlap_conflicts"], 1);
        assert_eq!(drift["lof"]["same_price_comparison"], "unavailable");
        for (k, v) in [
            ("total", json!(99)),
            ("page", json!(2)),
            ("size", json!(3001)),
            ("total_pages", json!(2)),
            ("realtime_available", json!(true)),
            ("data_type", json!("realtime")),
        ] {
            let mut bad = a.clone();
            bad["meta"][k] = v;
            assert!(run_pair(&a, &bad).is_err())
        }
        let mut bad = a.clone();
        bad["data"][1]["code"] = json!("000001");
        assert!(run_pair(&a, &bad).is_err());
        let mut bad = a.clone();
        bad["data"][0]
            .as_object_mut()
            .unwrap()
            .remove("purchase_status");
        assert!(run_pair(&a, &bad).is_err());
        assert!(run_pair(&a, &fixture(0)).is_err());
        assert!(compare(a.to_string().as_bytes()).is_err());
        assert!(compare(format!("{a}{a}{a}").as_bytes()).is_err());
        assert!(compare(&vec![b' '; MAX + 1]).is_err());
    }
}
