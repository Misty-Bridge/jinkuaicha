//! Closed expression grammar. Programs contain no code or database handles.
use serde_json::{json, Value};
use std::collections::HashMap;

pub const FIELDS: &[&str] = &[
    "open",
    "high",
    "low",
    "close",
    "volume",
    "amount",
    "change_pct",
    "nav",
    "premium_rate",
    "realtime_price",
    "realtime_nav",
    "realtime_premium",
    "premium_3d",
    "turnover_rate",
    "volume_ratio",
    "float_share",
    "total_share",
    "limit_up",
    "limit_down",
    "aum",
    "redeem_days",
    "purchase_fee",
    "redeem_fee",
    "purchase_limit",
];
const FUNCTIONS: &[&str] = &["abs", "min", "max", "round", "ifnone"];
pub const MAX_FORMULAS: usize = 10;
pub const MAX_FUNDS: usize = 200;
const MAX_NODES: usize = 100;
const MAX_DEPTH: usize = 24;

#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    Syntax(usize),
    Budget,
    Unknown,
    Duplicate,
    Cycle,
}
type Result<T> = std::result::Result<T, Error>;

#[derive(Debug)]
enum Expr {
    Literal(f64),
    Name(String),
    Neg(Box<Expr>),
    Binary(String, Box<Expr>, Box<Expr>),
    Chain(Box<Expr>, Vec<(String, Expr)>),
    Choose(Box<Expr>, Box<Expr>, Box<Expr>),
    Call(String, Vec<Expr>),
}

struct Parser<'a> {
    source: &'a str,
    pos: usize,
    nodes: usize,
    names: Vec<String>,
}
impl<'a> Parser<'a> {
    fn rest(&mut self) -> &'a str {
        let s = self.source[self.pos..].trim_start();
        self.pos = self.source.len() - s.len();
        s
    }
    fn take(&mut self, t: &str) -> bool {
        let s = self.rest();
        if !s.starts_with(t) {
            return false;
        }
        if matches!(t, "if" | "else") && s[t.len()..].chars().next().is_some_and(ident) {
            return false;
        }
        self.pos += t.len();
        true
    }
    fn need(&mut self, t: &str) -> Result<()> {
        if self.take(t) {
            Ok(())
        } else {
            Err(Error::Syntax(self.pos))
        }
    }
    fn count(&mut self) -> Result<()> {
        self.nodes += 1;
        if self.nodes > MAX_NODES {
            Err(Error::Budget)
        } else {
            Ok(())
        }
    }
    fn atom(&mut self, d: usize) -> Result<Expr> {
        self.count()?;
        if self.take("(") {
            let e = self.parse(0, d + 1)?;
            self.need(")")?;
            return Ok(e);
        }
        if self.take("-") {
            return Ok(Expr::Neg(Box::new(self.parse(5, d + 1)?)));
        }
        let s = self.rest();
        let first = s.chars().next().ok_or(Error::Syntax(self.pos))?;
        if first.is_ascii_digit() || first == '.' {
            let mut n = 0;
            let mut dot = false;
            for b in s.bytes() {
                if b == b'.' && !dot {
                    dot = true
                } else if !b.is_ascii_digit() {
                    break;
                }
                n += 1;
            }
            if matches!(s.as_bytes().get(n), Some(b'e' | b'E')) {
                n += 1;
                if matches!(s.as_bytes().get(n), Some(b'+' | b'-')) {
                    n += 1;
                }
                n += s[n..].bytes().take_while(u8::is_ascii_digit).count();
            }
            let number = s[..n]
                .parse::<f64>()
                .ok()
                .filter(|x| x.is_finite())
                .ok_or(Error::Syntax(self.pos))?;
            self.pos += n;
            return Ok(Expr::Literal(number));
        }
        if !ident(first) {
            return Err(Error::Syntax(self.pos));
        }
        let name = &s[..s.find(|c| !ident(c)).unwrap_or(s.len())];
        self.pos += name.len();
        if !self.take("(") {
            self.names.push(name.to_owned());
            return Ok(Expr::Name(name.into()));
        }
        if !FUNCTIONS.contains(&name) {
            return Err(Error::Unknown);
        }
        let mut args = Vec::new();
        loop {
            args.push(self.parse(0, d + 1)?);
            if !self.take(",") {
                break;
            }
        }
        self.need(")")?;
        let valid = match name {
            "abs" => args.len() == 1,
            "round" => args.len() <= 2,
            "ifnone" => args.len() == 2,
            _ => args.len() >= 2,
        };
        if !valid {
            return Err(Error::Syntax(self.pos));
        }
        Ok(Expr::Call(name.into(), args))
    }
    fn comparison(&mut self) -> Option<&'static str> {
        ["<=", ">=", "==", "!=", "<", ">"]
            .into_iter()
            .find(|op| self.take(op))
    }
    fn parse(&mut self, min: u8, d: usize) -> Result<Expr> {
        if d > MAX_DEPTH {
            return Err(Error::Budget);
        }
        let mut lhs = self.atom(d)?;
        loop {
            if min <= 2 {
                let mut chain = vec![];
                while let Some(op) = self.comparison() {
                    self.count()?;
                    chain.push((op.into(), self.parse(3, d + 1)?));
                }
                if !chain.is_empty() {
                    lhs = Expr::Chain(Box::new(lhs), chain);
                    continue;
                }
            }
            let candidate = [("**", 6), ("*", 4), ("/", 4), ("%", 4), ("+", 3), ("-", 3)]
                .into_iter()
                .find(|(op, _)| self.rest().starts_with(op));
            let Some((op, prec)) = candidate.filter(|(_, prec)| *prec >= min) else {
                break;
            };
            self.pos += op.len();
            self.count()?;
            let rhs = self.parse(if op == "**" { prec } else { prec + 1 }, d + 1)?;
            lhs = Expr::Binary(op.into(), Box::new(lhs), Box::new(rhs));
        }
        if min == 0 && self.take("?") {
            self.count()?;
            let yes = self.parse(0, d + 1)?;
            self.need(":")?;
            let no = self.parse(0, d + 1)?;
            lhs = Expr::Choose(Box::new(lhs), Box::new(yes), Box::new(no));
        } else if min == 0 && self.take("if") {
            self.count()?;
            let test = self.parse(2, d + 1)?;
            self.need("else")?;
            let no = self.parse(0, d + 1)?;
            lhs = Expr::Choose(Box::new(test), Box::new(lhs), Box::new(no));
        }
        Ok(lhs)
    }
}
fn ident(c: char) -> bool {
    c == '_' || c.is_alphanumeric()
}

#[derive(Clone, Copy)]
enum Scalar {
    Num(f64),
    Bool(bool),
}
impl Scalar {
    fn number(self) -> f64 {
        match self {
            Self::Num(x) => x,
            Self::Bool(b) => u8::from(b) as f64,
        }
    }
    fn new(x: f64) -> Option<Self> {
        x.is_finite().then_some(Self::Num(x))
    }
}
type Context<'a> = HashMap<&'a str, Option<Scalar>>;

impl Expr {
    fn eval(&self, ctx: &Context<'_>) -> Option<Scalar> {
        let num = |e: &Self| e.eval(ctx).map(Scalar::number);
        let result = match self {
            Self::Literal(x) => *x,
            Self::Name(name) => return *ctx.get(name.as_str())?,
            Self::Neg(x) => -num(x)?,
            Self::Binary(op, a, b) => {
                let (a, b) = (num(a)?, num(b)?);
                match op.as_str() {
                    "+" => a + b,
                    "-" => a - b,
                    "*" => a * b,
                    "/" if b != 0. => a / b,
                    "%" if b != 0. => {
                        let r = a % b;
                        if r != 0. && r.signum() != b.signum() {
                            r + b
                        } else {
                            r
                        }
                    }
                    "**" if b.abs() <= 1024. => a.powf(b),
                    _ => return None,
                }
            }
            Self::Chain(first, ops) => {
                let mut a = num(first)?;
                let mut ok = true;
                for (op, next) in ops {
                    let b = num(next)?;
                    ok &= match op.as_str() {
                        "==" => a == b,
                        "!=" => a != b,
                        ">=" => a >= b,
                        "<=" => a <= b,
                        ">" => a > b,
                        _ => a < b,
                    };
                    a = b;
                }
                return Some(Scalar::Bool(ok));
            }
            Self::Choose(test, yes, no) => {
                return if num(test).unwrap_or(0.) != 0. {
                    yes.eval(ctx)
                } else {
                    no.eval(ctx)
                }
            }
            Self::Call(name, args) => {
                if name == "ifnone" {
                    return args[0].eval(ctx).or_else(|| args[1].eval(ctx));
                }
                let x = num(&args[0])?;
                match name.as_str() {
                    "abs" => x.abs(),
                    "round" => {
                        let n = if args.len() == 1 { 0. } else { num(&args[1])? };
                        if n.fract() != 0. || n.abs() > 15. {
                            return None;
                        }
                        if n < 0. {
                            let scale = 10_f64.powi(-n as i32);
                            (x / scale).round_ties_even() * scale
                        } else {
                            format!("{x:.digits$}", digits = n as usize).parse().ok()?
                        }
                    }
                    _ => args[1..].iter().try_fold(x, |v, e| {
                        Some(if name == "min" {
                            v.min(num(e)?)
                        } else {
                            v.max(num(e)?)
                        })
                    })?,
                }
            }
        };
        Scalar::new(result)
    }
}

#[derive(Debug)]
pub struct Program(Vec<(String, Expr)>);
impl Program {
    /// Validate all branches, including dependencies in unselected branches.
    pub fn compile(items: &[(String, String)]) -> Result<Self> {
        if items.len() > MAX_FORMULAS {
            return Err(Error::Budget);
        }
        let mut pending = vec![];
        for (i, (name, src)) in items.iter().enumerate() {
            if name.trim().is_empty() || name.chars().count() > 100 || src.chars().count() > 1000 {
                return Err(Error::Budget);
            }
            if FIELDS.contains(&name.as_str())
                || FUNCTIONS.contains(&name.as_str())
                || matches!(name.as_str(), "if" | "else")
                || items[..i].iter().any(|(other, _)| name == other)
            {
                return Err(Error::Duplicate);
            }
            let mut p = Parser {
                source: src,
                pos: 0,
                nodes: 0,
                names: vec![],
            };
            let tree = p.parse(0, 0)?;
            if !p.rest().is_empty() {
                return Err(Error::Syntax(p.pos));
            }
            p.names.retain(|n| !FIELDS.contains(&n.as_str()));
            if p.names.iter().any(|n| !items.iter().any(|(k, _)| n == k)) {
                return Err(Error::Unknown);
            }
            pending.push((name.clone(), tree, p.names));
        }
        let mut sorted = Vec::new();
        while !pending.is_empty() {
            let i = pending
                .iter()
                .position(|(_, _, refs)| refs.iter().all(|r| sorted.iter().any(|(k, _)| r == k)))
                .ok_or(Error::Cycle)?;
            let (name, e, _) = pending.remove(i);
            sorted.push((name, e))
        }
        Ok(Self(sorted))
    }
    pub fn evaluate(&self, row: &Value) -> Value {
        let mut ctx = Context::new();
        for &k in FIELDS {
            ctx.insert(k, row[k].as_f64().and_then(Scalar::new));
        }
        let mut out = json!({});
        for (name, e) in &self.0 {
            let r = e.eval(&ctx);
            ctx.insert(name, r);
            out[name] = match r {
                Some(Scalar::Num(n)) => json!(n),
                Some(Scalar::Bool(b)) => json!(b),
                None => Value::Null,
            };
        }
        out
    }
    pub fn batch(&self, rows: &[Value]) -> Result<Vec<Value>> {
        if rows.len() > MAX_FUNDS {
            return Err(Error::Budget);
        }
        Ok(rows.iter().map(|r| self.evaluate(r)).collect())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    fn calc(input: &str) -> Value {
        Program::compile(&[("x".into(), input.into())])
            .unwrap()
            .evaluate(&json!({"close":2.0,"nav":1.0}))["x"]
            .clone()
    }
    #[test]
    fn grammar() {
        assert_eq!(FIELDS.len(), 24);
        assert_eq!(calc("1 < close <= 2"), true);
        assert_eq!(calc("(-2**2)+2**3**2"), 508.);
        assert_eq!(calc("round(2.675,2)"), 2.67);
        assert_eq!(calc("close>nav ? (1 ? max(1,abs(-3)) : 9) : 0"), 3.);
        assert_eq!(calc("3 if nav>0 else 1/0"), 3.);
        assert_eq!(calc("ifnone(low,4) + (-5%3)"), 5.);
        for s in [
            "1/0",
            "low+1",
            "1%0",
            "2**100000",
            "(-1)**0.5",
            "round(nav,100)",
        ] {
            assert!(calc(s).is_null())
        }
    }
    #[test]
    fn budgets_and_references() {
        let compile = |a: &str, b: &str| {
            Program::compile(&[("甲".into(), a.into()), ("乙".into(), b.into())])
        };
        assert_eq!(
            compile("乙*2", "close+1")
                .unwrap()
                .evaluate(&json!({"close":1}))["甲"],
            4.
        );
        assert_eq!(compile("乙", "甲").unwrap_err(), Error::Cycle);
        assert_eq!(compile("1?0:甲", "1").unwrap_err(), Error::Cycle);
        for s in [
            "abc", "abc(1)", "nav.x", "nav[1]", "round()", "max(1)", "1?1:foo", "'x'", "1e999",
            "1 ? 2",
        ] {
            assert!(compile(s, "1").is_err())
        }
        assert!(compile(&"-".repeat(999), "1").is_err());
        assert!(compile(&"1+".repeat(60), "1").is_err());
        assert!(compile("1", "1")
            .unwrap()
            .batch(&vec![Value::Null; 201])
            .is_err());
    }
}
