use serde::Deserialize;
use std::io::{self, Read};
use std::process::ExitCode;

const LIMIT: u64 = 16 * 1024;

#[derive(Deserialize)]
struct Probe {
    status: String,
}

#[derive(Deserialize)]
struct Health {
    code: u16,
    data: Dependencies,
}

#[derive(Deserialize)]
struct Dependencies {
    status: String,
    database: String,
}

fn valid(endpoint: &str, input: &str) -> bool {
    let mut parts = input.rsplitn(3, '\n');
    let (Some(mime), Some("200"), Some(body)) = (parts.next(), parts.next(), parts.next()) else {
        return false;
    };
    if !mime
        .split(';')
        .next()
        .unwrap_or("")
        .trim()
        .eq_ignore_ascii_case("application/json")
    {
        return false;
    }
    match endpoint {
        "healthz" | "readyz" => serde_json::from_str::<Probe>(body).is_ok_and(|p| p.status == "ok"),
        "api/v1/health" => serde_json::from_str::<Health>(body)
            .is_ok_and(|h| h.code == 0 && h.data.status == "ok" && h.data.database == "ok"),
        _ => false,
    }
}

fn main() -> ExitCode {
    let mut data = String::new();
    let mut args = std::env::args().skip(1);
    let Some(endpoint) = args.next() else {
        return ExitCode::FAILURE;
    };
    if args.next().is_none()
        && io::stdin()
            .take(LIMIT + 1)
            .read_to_string(&mut data)
            .is_ok_and(|n| n <= LIMIT as usize)
        && valid(&endpoint, &data)
    {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn probe() {
        let good = "{\"status\":\"ok\"}\n200\napplication/json; charset=utf-8";
        for path in ["healthz", "readyz"] {
            assert!(valid(path, good));
            for bad in [
                good.replace("200", "301"),
                good.replace("application/json", "text/html"),
                good.replace("ok", "degraded"),
                good.replace('{', "{\"status\":\"error\","),
                good.replace('}', "} extra"),
            ] {
                assert!(!valid(path, &bad));
            }
        }
        assert!(!valid("other", good));
    }
    #[test]
    fn dependencies() {
        let body = r#"{"code":0,"data":{"database":"ok","status":"ok","redis":"unavailable"}}"#;
        let check = |s: &str| valid("api/v1/health", &format!("{s}\n200\napplication/json"));
        assert!(check(body));
        assert!(!check(&body.replace('0', "false")));
        assert!(!check(&body.replace("database", "db")));
        assert!(!check(&body.replacen("ok", "error", 1)));
        assert!(!check(&body.replace("status", "state")));
    }
}
