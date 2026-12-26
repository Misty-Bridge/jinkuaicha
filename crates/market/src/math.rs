//! Percentage units throughout. Match Python round(float, n) on the binary value,
//! including decimal ties where scaling then rounding changes the result.
use serde_json::{json, Value};

fn rounded(x: f64, digits: usize) -> Option<f64> {
    if !x.is_finite() {
        return None;
    }
    format!("{x:.digits$}").parse().ok()
}

pub fn premium(price: Option<f64>, nav: Option<f64>) -> Option<f64> {
    ratio(price, nav, 4)
}
pub(crate) fn valid_price(value: &f64) -> bool {
    value.is_finite() && *value > 0.
}
fn ratio(price: Option<f64>, nav: Option<f64>, digits: usize) -> Option<f64> {
    let n = nav.filter(valid_price)?;
    rounded((price.filter(valid_price)? - n) / n * 100., digits)
}

/// Signed percentage as displayed, distinct from the four-place profit input.
pub fn displayed_premium(price: Option<f64>, nav: Option<f64>) -> Option<f64> {
    ratio(price, nav, 2)
}
pub fn purchase_allowed(status: Option<&str>) -> Option<bool> {
    match status {
        Some("open" | "restricted") => Some(true),
        Some("suspended") => Some(false),
        _ => None,
    }
}
pub fn average_3d(newest_first: &[Option<f64>]) -> Option<f64> {
    let mut valid = newest_first.iter().take(3).flatten().peekable();
    valid.peek()?;
    let (sum, count) = valid.fold((0., 0.), |(s, n), v| (s + v, n + 1.));
    rounded(sum / count, 4)
}

#[derive(Clone, Copy, Debug)]
pub struct Estimate {
    pub base: f64,
    pub nav: f64,
    pub change_pct: f64,
    pub coverage: f64,
}
impl Estimate {
    pub fn meaningful(self) -> bool {
        self.nav.is_finite()
            && (self.change_pct.abs() >= 1e-9 || (self.nav - self.base).abs() > 1e-9)
    }
}

/// Each pair is (portfolio weight %, optional quoted change %).
/// Missing quotes consume weight but contribute zero, as in processors/est_nav.py.
pub fn estimate(
    base: f64,
    holdings: &[(f64, Option<f64>)],
    index_change: Option<f64>,
) -> Option<Estimate> {
    if !base.is_finite() || base <= 0. {
        return None;
    }
    let (mut weight, mut change) = (0., 0.);
    for &(w, c) in holdings {
        if !w.is_finite() || w < 0. {
            return None;
        }
        weight += w;
        change += w * c.unwrap_or_default() / 100.;
    }
    if weight < 100. {
        change += (100. - weight) * index_change.unwrap_or_default() / 100.;
    }
    Some(Estimate {
        base,
        nav: rounded(base * (1. + change / 100.), 4)?,
        change_pct: rounded(change, 2)?,
        coverage: rounded(weight.min(100.), 2)?,
    })
}

#[derive(Default, Clone)]
pub struct Quote {
    pub price: Option<f64>,
    pub amount: Option<f64>,
    pub volume: Option<i64>,
    pub change_pct: Option<f64>,
    pub turnover_rate: Option<f64>,
    pub suspended: Option<bool>,
    pub estimate: Option<Estimate>,
    pub estimate_time: Option<String>,
}

fn num(row: &Value, key: &str) -> Option<f64> {
    row[key].as_f64()
}

fn common(row: &mut Value, chart: bool) {
    let rates = row
        .as_object_mut()
        .and_then(|o| o.remove("rates"))
        .unwrap_or_default();
    let rates: Vec<_> = rates
        .as_array()
        .into_iter()
        .flatten()
        .map(Value::as_f64)
        .collect();
    row["avg_premium_3d"] = json!(average_3d(&rates));
    let vol = num(row, "volume").filter(|v| *v > 0.);
    let close = num(row, "close").filter(|v| *v > 0.);
    let shares = vol
        .zip(num(row, "turnover_rate").filter(|v| *v > 0.))
        .and_then(|(v, t)| rounded(v / t, 2))
        .or(num(row, "float_share"));
    row["on_exchange_shares"] = json!(shares);
    let amt = num(row, "amount").unwrap_or_default();
    if let Some((v, c)) = vol.zip(close) {
        if amt == 0. || (!chart && (amt - v).abs() < 0.02) {
            row["amount"] = json!(rounded(v * 100. * c, 2));
        }
    }
}

pub(crate) fn normalize(row: &mut Value, q: &Quote) {
    if let Some(v) = q.volume {
        row["volume"] = json!(v)
    }
    if let Some(v) = q.change_pct {
        row["change_pct"] = json!(v)
    }
    if let Some(v) = q.turnover_rate {
        row["turnover_rate"] = json!(v)
    }
    let suspended = q
        .suspended
        .or(row["is_suspended"].as_bool())
        .unwrap_or(row["suspension_status"] == "suspended");
    row["is_suspended"] = json!(suspended);
    row["filter_amount"] = json!(num(row, "amount")
        .unwrap_or_default()
        .max(q.amount.unwrap_or_default()));
    common(row, false);
    if let Some(a) = q.amount {
        row["realtime_amount"] = json!(a);
        if a > 0. {
            row["amount"] = json!(a)
        }
    }
    let current = q.price.filter(valid_price);
    if let Some(p) = current {
        row["realtime_price"] = json!(p)
    }
    let price = current.or(num(row, "close").filter(valid_price));
    row["price"] = json!(price);
    row["premium_rate"] = json!(displayed_premium(price, num(row, "nav")));
    row["premium_status"] = json!(num(row, "premium_rate").map(|r| if r > 0. {
        "溢价"
    } else if r < 0. {
        "折价"
    } else {
        "平价"
    }));
    row["can_purchase"] = json!(purchase_allowed(row["purchase_status"].as_str()));
    let est = q.estimate.filter(|e| e.meaningful());
    row["est_nav"] = json!(est.map(|e| e.nav));
    row["est_change_pct"] = json!(est.map(|e| e.change_pct));
    row["est_coverage"] = json!(q.estimate.map(|e| e.coverage));
    row["est_nav_time"] = json!(q.estimate_time);
    row["est_premium_rate"] = json!(ratio(price, est.map(|e| e.nav), 2));
    if let Some((c, p)) = num(row, "close")
        .filter(|c| *c > 0.)
        .zip(num(row, "change_pct"))
    {
        row["change_amount"] = json!(rounded(p / 100. * c, 4));
    }
}

pub(crate) fn history(row: &mut Value) {
    common(row, true);
    let actual = num(row, "nav").filter(|n| *n > 0. && row["nav_date"] == row["date"]);
    let est = num(row, "est_nav").filter(|v| {
        num(row, "est_change_pct").is_some_and(|c| c.abs() >= 1e-9)
            || num(row, "base_nav").is_some_and(|n| (v - n).abs() > 1e-9)
    });
    if est.is_none() {
        row["est_nav"] = Value::Null;
        row["est_nav_time"] = Value::Null;
    }
    row["est_nav_realized"] = json!(actual);
    row["est_nav_error"] = json!(premium(est, actual));
    row["price"] = row["close"].take();
    if let Some(o) = row.as_object_mut() {
        for k in ["close", "float_share", "base_nav", "est_change_pct"] {
            o.remove(k);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn python_rounding_and_missing_values() {
        for (v, n, expected) in [(2.5, 0, 2.), (0.5, 0, 0.), (-2.5, 0, -2.), (0.125, 2, 0.12)] {
            assert_eq!(rounded(v, n), Some(expected));
        }
        assert_eq!(rounded(2.675, 2), Some(2.67));
        assert_eq!(rounded(1.125, 2), Some(1.12));
        assert_eq!(premium(Some(1.), Some(3.)), Some(-66.6667));
        for bad in [0., -1., f64::NAN, f64::INFINITY, f64::NEG_INFINITY] {
            assert_eq!(premium(Some(bad), Some(1.)), None);
            assert_eq!(displayed_premium(Some(1.), Some(bad)), None);
        }
        for nav in [None, Some(0.), Some(-1.), Some(f64::NAN)] {
            assert_eq!(premium(Some(1.), nav), None)
        }
        assert_eq!(
            average_3d(&[None, Some(1.), Some(-2.), Some(90.)]),
            Some(-0.5)
        );
        assert_eq!(average_3d(&[None, None, None, Some(1.)]), None);
    }
    #[test]
    fn weights_and_zero_input() {
        let e = estimate(1., &[(20., Some(3.)), (30., None)], Some(-2.)).unwrap();
        assert_eq!((e.nav, e.change_pct, e.coverage), (0.996, -0.4, 50.));
        let e = estimate(1., &[(110., Some(1.))], Some(4.)).unwrap();
        assert_eq!((e.change_pct, e.coverage), (1.1, 100.));
        assert!(!estimate(1., &[], None).unwrap().meaningful());
        assert!(estimate(10., &[], Some(0.003)).unwrap().meaningful());
    }
    #[test]
    fn display_separates_prices() {
        let mut row = json!({"close":1.0,"nav":1.1,"amount":12000,"purchase_status":"restricted",
        "volume":100,"turnover_rate":2,"suspension_status":"suspended"});
        let q = Quote {
            price: Some(1.2),
            amount: Some(900.),
            estimate: estimate(1., &[], Some(2.)),
            ..Default::default()
        };
        normalize(&mut row, &q);
        assert_eq!(row["premium_rate"], 9.09);
        assert_eq!(row["est_premium_rate"], 17.65);
        assert_eq!(row["nav"], 1.1);
        assert_eq!(row["amount"], 900.);
        assert_eq!(row["filter_amount"], 12000.);
        assert_eq!(row["on_exchange_shares"], 50.);
        assert_eq!(row["can_purchase"], true);
        assert_eq!(row["is_suspended"], true);
    }
    #[test]
    fn realized_only_for_actual_date() {
        let mut row = json!({"nav":1.0,"nav_date":"2026-01-02","date":"2026-01-05","base_nav":1.0,"est_nav":1.02,"est_nav_time":"2026-01-05T17:20:00+08:00"});
        let mut same = row.clone();
        same["nav_date"] = same["date"].clone();
        history(&mut row);
        assert!(row["est_nav_error"].is_null() && row["est_nav_realized"].is_null());
        assert_eq!(row["est_nav_time"], "2026-01-05T17:20:00+08:00");
        history(&mut same);
        assert_eq!(same["est_nav_error"], 2.);
    }
}
