//! Fixed supplier endpoints. The sole endpoint override is compiled into unit tests.
use crate::{valid, Frame, Job};
use chrono::{FixedOffset, NaiveDateTime, Timelike};
use reqwest::{redirect::Policy, Client};
use serde_json::{json, Value};
use std::{
    collections::BTreeMap,
    sync::Mutex,
    time::{Duration, Instant},
};

const QT: &str = "https://qt.gtimg.cn";
const NAV: &str = "https://api.fund.eastmoney.com";
const BAR: &str = "https://web.ifzq.gtimg.cn";
const INFO: &str = "https://fundf10.eastmoney.com";
const MAX: usize = 1024 * 1024;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub(crate) enum Fault {
    Unverified,
    Unsupported,
    Blocked,
    Transport,
    Invalid,
    Stale,
    Storage,
}
impl Fault {
    pub fn tag(self) -> &'static str {
        match self {
            Self::Unverified => "unverified_holdings",
            Self::Unsupported => "unsupported_asset",
            Self::Blocked => "blocked",
            Self::Transport => "transport_error",
            Self::Invalid => "invalid",
            Self::Stale => "stale",
            Self::Storage => "database_error",
        }
    }
}
impl From<sqlx::Error> for Fault {
    fn from(_: sqlx::Error) -> Self {
        Self::Storage
    }
}
pub(crate) type Result<T> = std::result::Result<T, Fault>;

pub(crate) struct Vendor {
    client: Client,
    cooldown: Mutex<BTreeMap<&'static str, Instant>>,
    #[cfg(test)]
    pub mock: String,
}
pub(crate) fn symbol(code: &str) -> String {
    format!(
        "{}{code}",
        if code.starts_with(['5', '6']) {
            "sh"
        } else {
            "sz"
        }
    )
}
impl Vendor {
    pub fn new(seconds: u64) -> Result<Self> {
        let client = Client::builder()
            .redirect(Policy::none())
            .no_proxy()
            .https_only(!cfg!(test))
            .connect_timeout(Duration::from_secs(3))
            .timeout(Duration::from_secs(seconds.min(15)))
            .pool_max_idle_per_host(1)
            .build()
            .map_err(|_| Fault::Transport)?;
        Ok(Self {
            client,
            cooldown: Mutex::new(BTreeMap::new()),
            #[cfg(test)]
            mock: String::new(),
        })
    }
    async fn read(&self, host: &'static str, path: &str) -> Result<String> {
        if self
            .cooldown
            .lock()
            .map_err(|_| Fault::Blocked)?
            .get(host)
            .is_some_and(|until| *until > Instant::now())
        {
            return Err(Fault::Blocked);
        }
        #[cfg(test)]
        let origin = {
            if !self.mock.starts_with("http://127.0.0.1:") {
                return Err(Fault::Blocked);
            }
            &self.mock
        };
        #[cfg(not(test))]
        let origin = host;
        let mut request = self.client.get(format!("{origin}{path}"));
        if host == NAV {
            request = request.header(reqwest::header::REFERER, "https://fundf10.eastmoney.com/");
        }
        let mut response = request.send().await.map_err(|_| Fault::Transport)?;
        if response.status().is_client_error()
            || response.status().is_redirection()
            || response.headers().contains_key("retry-after")
        {
            let pause = response
                .headers()
                .get("retry-after")
                .and_then(|s| s.to_str().ok())
                .and_then(|s| s.parse::<u64>().ok())
                .unwrap_or(86400)
                .max(300);
            let end = Instant::now()
                .checked_add(Duration::from_secs(pause))
                .unwrap_or_else(|| Instant::now() + Duration::from_secs(86400));
            self.cooldown
                .lock()
                .map_err(|_| Fault::Blocked)?
                .insert(host, end);
            return Err(Fault::Blocked);
        }
        if !response.status().is_success() {
            return Err(Fault::Transport);
        }
        if response.content_length().is_some_and(|n| n > MAX as u64) {
            return Err(Fault::Invalid);
        }
        let mut body = Vec::new();
        while let Some(chunk) = response.chunk().await.map_err(|_| Fault::Transport)? {
            if body.len() + chunk.len() > MAX {
                return Err(Fault::Invalid);
            }
            body.extend_from_slice(&chunk);
        }
        if body.is_empty() {
            return Err(Fault::Invalid);
        }
        if host == QT {
            let (s, _, errors) = encoding_rs::GBK.decode(&body);
            if errors {
                return Err(Fault::Invalid);
            }
            Ok(s.into_owned())
        } else {
            String::from_utf8(body).map_err(|_| Fault::Invalid)
        }
    }
    pub async fn quotes(&self, symbols: &[String]) -> Result<Vec<String>> {
        if symbols.is_empty()
            || symbols.len() > 50
            || !symbols.iter().all(|x| {
                x.strip_prefix("sh")
                    .or_else(|| x.strip_prefix("sz"))
                    .is_some_and(valid)
            })
        {
            return Err(Fault::Invalid);
        }
        let text = self.read(QT, &format!("/q={}", symbols.join(","))).await?;
        let mut lines = vec![];
        for line in text
            .split_terminator(';')
            .map(str::trim)
            .filter(|s| !s.is_empty())
        {
            let key = line
                .split_once('=')
                .and_then(|(v, _)| v.strip_prefix("v_"))
                .ok_or(Fault::Invalid)?;
            if !symbols.iter().any(|s| s == key) {
                return Err(Fault::Invalid);
            }
            lines.push(line.to_owned());
        }
        if lines.is_empty() {
            return Err(Fault::Invalid);
        }
        Ok(lines)
    }
    pub async fn f10(&self, code: &str, section: &str) -> Result<String> {
        if !valid(code) {
            return Err(Fault::Invalid);
        }
        let path = match section {
            "info" => format!("/jbgk_{code}.html"),
            "fee" => format!("/jjfl_{code}.html"),
            "holdings" => format!("/FundArchivesDatas.aspx?type=jjcc&code={code}&topline=10"),
            _ => return Err(Fault::Invalid),
        };
        self.read(INFO, &path).await
    }
    pub async fn fetch(&self, job: Job, codes: &[String], clock: NaiveDateTime) -> Result<Frame> {
        if codes.is_empty() || codes.len() > 50 || codes.iter().any(|c| !valid(c)) {
            return Err(Fault::Invalid);
        }
        let mut frame = Frame {
            at: clock
                .and_local_timezone(FixedOffset::east_opt(28800).unwrap())
                .single()
                .ok_or(Fault::Invalid)?,
            trading_days: Default::default(),
            codes: Default::default(),
            quotes: vec![],
            nav: Default::default(),
            bars: json!({"code":0,"data":{}}),
        };
        match job {
            Job::Quote => {
                frame.quotes = self
                    .quotes(&codes.iter().map(|c| symbol(c)).collect::<Vec<_>>())
                    .await?
            }
            Job::Nav | Job::Bar => {
                for (i, code) in codes.iter().enumerate() {
                    if i > 0 {
                        tokio::time::sleep(Duration::from_millis(250)).await
                    }
                    let sym = symbol(code);
                    let raw = if job == Job::Nav {
                        self.read(
                            NAV,
                            &format!("/f10/lsjz?fundCode={code}&pageIndex=1&pageSize=5"),
                        )
                        .await?
                    } else {
                        self.read(
                            BAR,
                            &format!("/appstock/app/fqkline/get?param={sym},day,,,10,qfq"),
                        )
                        .await?
                    };
                    let mut obj: Value = serde_json::from_str(&raw).map_err(|_| Fault::Invalid)?;
                    if job == Job::Nav {
                        if obj["ErrCode"] != 0 {
                            return Err(Fault::Invalid);
                        }
                        let first = obj["Data"]["LSJZList"][0].take();
                        frame.nav.insert(
                            code.clone(),
                            json!({"ErrCode":0,"Data":{"LSJZList":[first]}}),
                        );
                    } else {
                        if obj["code"] != 0 {
                            return Err(Fault::Invalid);
                        }
                        let rows = &obj["data"][&sym];
                        let day = rows["day"]
                            .as_array()
                            .filter(|r| !r.is_empty())
                            .or_else(|| rows["qfqday"].as_array())
                            .ok_or(Fault::Invalid)?;
                        let latest = day
                            .last()
                            .and_then(|r| r[0].as_str())
                            .ok_or(Fault::Invalid)?;
                        if latest != clock.date().to_string() {
                            return Err(Fault::Stale);
                        }
                        frame.bars["data"][sym] =
                            json!({"day":&day[day.len().saturating_sub(10)..]});
                    }
                }
            }
            Job::Archive => {}
            _ => return Err(Fault::Invalid),
        }
        Ok(frame)
    }
}
pub(crate) fn validate_fresh(frame: &Frame, job: Job, codes: &[String]) -> Result<()> {
    let now = frame.beijing();
    let minute = now.hour() * 60 + now.minute();
    if job == Job::Quote {
        for line in &frame.quotes {
            let source = line
                .split('~')
                .nth(30)
                .and_then(|s| NaiveDateTime::parse_from_str(s, "%Y%m%d%H%M%S").ok())
                .ok_or(Fault::Invalid)?;
            if source.date() < now.date() {
                return Err(Fault::Stale);
            }
            let point = crate::quote(line, now).ok_or(Fault::Invalid)?;
            if ((570..=690).contains(&minute) || (780..=900).contains(&minute))
                && (now - point.observed).num_seconds() >= 360
            {
                return Err(Fault::Stale);
            }
            if minute > 900 && point.observed.hour() < 15 {
                return Err(Fault::Stale);
            }
        }
    }
    if job == Job::Nav {
        for code in codes {
            let row = &frame.nav.get(code).ok_or(Fault::Invalid)?["Data"]["LSJZList"][0];
            let p = crate::nav_point(code, row, now).ok_or(Fault::Invalid)?;
            if (now.date() - p.day).num_days() > 14 {
                return Err(Fault::Stale);
            }
        }
    }
    Ok(())
}
