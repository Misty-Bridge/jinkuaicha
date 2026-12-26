//! Offline, local-only public market transfer. See CLOSING.md.
use futures_util::TryStreamExt;
#[cfg(any(target_os = "linux", test))]
use sqlx::Connection;
use sqlx::PgConnection;
use std::time::Duration;
type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;

const SNAP:&str="code,name,fund_type,market,trade_date,close,nav,premium_rate,turnover_rate,change_pct,amount,volume,float_share,suspension_status,is_suspended,aum,purchase_status";
const INFO: &str =
    "code,name,fund_type,index_code,market,aum,listing_date,redeem_days,qdii_quota_status";
const FEES:&str="code,purchase_fee_rate,redemption_fee_rate,purchase_limit,purchase_status,redeem_status,fetched_at";
const DAILY:&str="code,trade_date,open,high,low,close,volume,amount,nav,nav_date,suspension_status,nav_type,float_share,total_share,premium_rate,turnover_rate,change_pct";
const MEMBERS: &str = "SELECT DISTINCT code FROM fund_category WHERE category IN ('ETF','LOF') AND code IN (SELECT code FROM fund_snapshot)";
#[cfg(any(target_os = "linux", test))]
const SETTINGS: &str = "SET LOCAL statement_timeout='4s';SET LOCAL lock_timeout='500ms';
 SET LOCAL idle_in_transaction_session_timeout='12s'; SET LOCAL TIME ZONE 'Asia/Shanghai';
 SET LOCAL DateStyle='ISO, YMD'; SET LOCAL client_encoding='UTF8'; SET LOCAL max_parallel_workers_per_gather=0; SET LOCAL jit=off;";

async fn transfer(src: &mut PgConnection, dst: &mut PgConnection, days: u32) -> Result<()> {
    if !(1..=31).contains(&days) {
        return Err("range".into());
    }
    let excluded=sqlx::query_as::<_,(i64,i64)>("SELECT count(*) FILTER(WHERE category='ETF'),count(*) FILTER(WHERE category='LOF') FROM fund_category c WHERE category IN ('ETF','LOF') AND NOT EXISTS(SELECT FROM fund_snapshot s WHERE s.code=c.code)").fetch_one(&mut *src).await?;
    println!(
        "members without snapshot ETF={} LOF={}",
        excluded.0, excluded.1
    );
    let end=sqlx::query_scalar::<_,chrono::NaiveDate>(&format!(
        "SELECT max(trade_date) FROM fund_snapshot WHERE code IN ({MEMBERS}) HAVING count(*) BETWEEN 1 AND 4000 AND max(trade_date)<=current_date"))
        .fetch_one(&mut *src).await?;
    if end < chrono::NaiveDate::from_ymd_opt(1990, 1, 1).unwrap() {
        return Err("invalid closing date".into());
    }
    let start = end - chrono::Duration::days(i64::from(days - 1));
    sqlx::raw_sql(include_str!("../schema.sql"))
        .execute(&mut *dst)
        .await?;
    sqlx::raw_sql(&format!("CREATE TABLE expected_close AS SELECT {SNAP} FROM fund_snapshot WITH NO DATA; ALTER TABLE expected_close ADD PRIMARY KEY(code)")).execute(&mut *dst).await?;
    let member = format!("code IN ({MEMBERS})");
    let daily = format!("{member} AND trade_date BETWEEN DATE '{start}' AND DATE '{end}'");
    let selected = format!(
        "SELECT {DAILY} FROM fund_daily WHERE {daily}
        UNION ALL SELECT {DAILY} FROM fund_daily WHERE (code,trade_date) IN
        (SELECT code,trade_date FROM fund_snapshot WHERE {member} AND trade_date<DATE '{start}')"
    );
    let mut bytes = 0usize;
    for (table, cols, query, cap) in [
        (
            "fund_category",
            "code,category",
            "SELECT code,category FROM fund_category WHERE category IN ('ETF','LOF') AND code IN (SELECT code FROM fund_snapshot)".to_string(),
            8000,
        ),
        (
            "fund_info",
            INFO,
            format!("SELECT {INFO} FROM fund_info WHERE {member}"),
            4000,
        ),
        (
            "fund_fee",
            FEES,
            format!("SELECT {FEES} FROM fund_fee WHERE {member}"),
            4000,
        ),
        (
            "expected_close",
            SNAP,
            format!("SELECT {SNAP} FROM fund_snapshot WHERE {member}"),
            4000,
        ),
        ("fund_daily", DAILY, selected, 128000),
    ] {
        let mut stream = src
            .copy_out_raw(&format!("COPY ({query} LIMIT {}) TO STDOUT", cap + 1))
            .await?;
        let mut sink = dst
            .copy_in_raw(&format!("COPY {table}({cols}) FROM STDIN"))
            .await?;
        let mut buf = Vec::with_capacity(65536);
        while let Some(chunk) = stream.try_next().await? {
            bytes += chunk.len();
            if bytes > 48 * 1024 * 1024 {
                return Err("size".into());
            }
            buf.extend_from_slice(&chunk);
            if buf.len() >= 65536 {
                sink.send(&buf[..]).await?;
                buf.clear()
            }
        }
        if !buf.is_empty() {
            sink.send(&buf[..]).await?;
        }
        let n = sink.finish().await?;
        if n > cap || (n == 0 && table != "fund_fee") {
            return Err("coverage".into());
        }
        println!("{table} {n}");
    }
    sqlx::raw_sql("ANALYZE fund_daily;REFRESH MATERIALIZED VIEW fund_snapshot;")
        .execute(&mut *dst)
        .await?;
    let valid=sqlx::query_scalar::<_,bool>(&format!(
        "SELECT NOT EXISTS ((SELECT {SNAP} FROM expected_close EXCEPT SELECT {SNAP} FROM fund_snapshot)
        UNION ALL (SELECT {SNAP} FROM fund_snapshot EXCEPT SELECT {SNAP} FROM expected_close))
        AND NOT EXISTS (SELECT FROM fund_category c LEFT JOIN fund_info i USING(code) WHERE i.code IS NULL OR c.code !~ '^[0-9]{{6}}$')
        AND NOT EXISTS (SELECT FROM fund_daily WHERE nav IS NOT NULL AND
        (nav_type IS DISTINCT FROM 'confirmed' OR nav<=0 OR nav_date>trade_date OR nav::text='NaN'))"))
        .fetch_one(&mut *dst).await?;
    if !valid {
        return Err("mismatch".into());
    }
    let boards=sqlx::query_scalar::<_,serde_json::Value>(
        "SELECT jsonb_build_object('board',category,'members',count(*),
        'no_rate',count(*) FILTER(WHERE NOT priced),
        'halted',count(*) FILTER(WHERE priced AND is_suspended),
        'blocked',count(*) FILTER(WHERE priced AND NOT is_suspended AND purchase_status='suspended'),
        'visible',count(*) FILTER(WHERE priced AND NOT is_suspended AND purchase_status IS DISTINCT FROM 'suspended'),
        'missing_fee',count(*) FILTER(WHERE no_fee),'no_fee_row',count(*) FILTER(WHERE absent_fee),
        'missing_close_day',count(*) FILTER(WHERE trade_date IS NULL),'missing_nav_day',count(*) FILTER(WHERE no_day),
        'stale_close',count(*) FILTER(WHERE trade_date IS DISTINCT FROM $1))
        FROM (SELECT c.category,s.trade_date,s.is_suspended,s.purchase_status,
        f.code IS NULL AS absent_fee,f.code IS NULL OR f.purchase_fee_rate IS NULL AS no_fee,s.nav IS NOT NULL AND d.nav_date IS NULL AS no_day,
        coalesce(s.nav>0 AND s.nav<'Infinity'::numeric AND s.close>0 AND s.close<'Infinity'::numeric,false) AS priced
        FROM fund_category c JOIN fund_snapshot s USING(code) LEFT JOIN fund_fee f USING(code)
        LEFT JOIN fund_daily d ON d.code=s.code AND d.trade_date=s.trade_date) u GROUP BY category ORDER BY category")
        .bind(end).fetch_all(&mut *dst).await?;
    if boards.len() != 2 {
        return Err("boards".into());
    }
    println!("{start}..{end} bytes={bytes} {boards:?}");
    sqlx::raw_sql("DROP TABLE expected_close")
        .execute(dst)
        .await?;
    Ok(())
}

#[cfg(target_os = "linux")]
async fn run() -> Result<()> {
    use sqlx::postgres::{PgConnectOptions, PgSslMode};
    use std::os::unix::fs::FileTypeExt;
    let args: Vec<_> = std::env::args().skip(1).collect();
    let [mode, src_dir, port, db, days] = args.as_slice() else {
        return Err("arguments".into());
    };
    let keep = match &mode[..] {
        "--dry-run" => false,
        "--keep-stage" => true,
        _ => return Err("mode".into()),
    };
    if std::env::vars_os()
        .any(|(k, _)| k.to_string_lossy().starts_with("PG") || k == "DATABASE_URL")
        || !matches!(&src_dir[..], "/run/postgresql" | "/var/run/postgresql")
        || db.is_empty()
        || !db.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_')
        || db == "jkc_market_stage"
    {
        return Err("unsafe settings".into());
    }
    async fn open(dir: &str, port: u16, role: &str, db: &str) -> Result<PgConnection> {
        if !std::fs::symlink_metadata(format!("{dir}/.s.PGSQL.{port}"))?
            .file_type()
            .is_socket()
        {
            return Err("socket".into());
        }
        let opts = PgConnectOptions::new_without_pgpass()
            .socket(dir)
            .port(port)
            .username(role)
            .database(db)
            .ssl_mode(PgSslMode::Disable);
        Ok(PgConnection::connect_with(&opts).await?)
    }
    let mut src = open(src_dir, port.parse()?, "jkc_close_reader", db).await?;
    let mut dst = open(
        "/run/jkc-close-stage",
        55441,
        "jkc_close_stage",
        "jkc_market_stage",
    )
    .await?;
    sqlx::raw_sql(&format!("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY; {SETTINGS} SET LOCAL search_path=public; SET LOCAL row_security=off;")).execute(&mut src).await?;
    sqlx::raw_sql(&format!(
        "BEGIN; {SETTINGS} SET LOCAL search_path=jkc_close_stage;"
    ))
    .execute(&mut dst)
    .await?;
    let safe=sqlx::query_scalar::<_,bool>(
        "SELECT current_database()='jkc_market_stage' AND current_user='jkc_close_stage'
        AND current_schema()='jkc_close_stage' AND NOT EXISTS(SELECT FROM pg_class WHERE relnamespace='jkc_close_stage'::regnamespace)
        AND NOT EXISTS(SELECT FROM pg_roles WHERE rolname=current_user AND (rolsuper OR rolcreatedb OR rolcreaterole OR rolbypassrls))")
        .fetch_one(&mut dst).await?;
    let readonly=sqlx::query_scalar::<_,bool>(
        "SELECT current_user='jkc_close_reader' AND current_setting('transaction_read_only')='on'
        AND NOT EXISTS(SELECT FROM pg_roles WHERE rolname=current_user AND (rolsuper OR rolcreatedb OR rolcreaterole OR rolbypassrls))
        AND (SELECT count(*)=5 FROM pg_class WHERE relnamespace='public'::regnamespace
        AND relname IN ('fund_snapshot','fund_category','fund_info','fund_fee','fund_daily')
        AND relkind IN ('r','m','p') AND NOT has_any_column_privilege(oid,'INSERT,UPDATE') AND NOT has_table_privilege(oid,'INSERT,UPDATE,DELETE,TRUNCATE'))")
        .fetch_one(&mut src).await?;
    if !safe || !readonly {
        return Err("access".into());
    }
    transfer(&mut src, &mut dst, days.parse()?).await?;
    sqlx::raw_sql("ROLLBACK").execute(&mut src).await?;
    sqlx::raw_sql(if keep { "COMMIT" } else { "ROLLBACK" })
        .execute(&mut dst)
        .await?;
    println!(
        "{}",
        if keep {
            "isolated stage committed"
        } else {
            "dry run rolled back"
        }
    );
    Ok(())
}
#[cfg(not(target_os = "linux"))]
async fn run() -> Result<()> {
    let _ = transfer;
    Err("requires Linux peer".into())
}
#[tokio::main]
async fn main() {
    if !matches!(
        tokio::time::timeout(Duration::from_secs(40), run()).await,
        Ok(Ok(()))
    ) {
        eprintln!("transfer incomplete; check local peer access, limits, schema and coverage; verify stage before retry");
        std::process::exit(1)
    }
}

#[tokio::test]
#[ignore = "loopback isolated synthetic PostgreSQL only"]
async fn synthetic() -> Result<()> {
    const LOOPBACK: &str = "postgresql://postgres@127.0.0.1:55432/jkc_market?sslmode=disable";
    let mut src = PgConnection::connect(LOOPBACK).await?;
    let mut dst = PgConnection::connect(LOOPBACK).await?;
    sqlx::raw_sql("
    CREATE TEMP TABLE fund_info AS SELECT lpad(i::text,6,'0') code,'sample' name,'index' fund_type,
        NULL::text index_code,'SH' market,10 aum,NULL::date listing_date,2 redeem_days,'open' qdii_quota_status,
        'excluded' internal_tag FROM generate_series(1,2200) i;
    CREATE TEMP TABLE fund_category AS SELECT code,CASE WHEN code<='000500' THEN 'LOF' ELSE 'ETF' END category FROM fund_info;
    INSERT INTO fund_category VALUES ('000001','ETF'),('000002','OTHER'),('999999','LOF');
    CREATE TEMP TABLE fund_fee AS SELECT code,0.0012 purchase_fee_rate,0.005 redemption_fee_rate,
        NULL::numeric purchase_limit,CASE WHEN code='000005' THEN 'suspended' END purchase_status,
        NULL::text redeem_status,now() fetched_at FROM fund_info WHERE code<>'000002';
    UPDATE fund_fee SET purchase_fee_rate=NULL WHERE code='000006';
    CREATE TEMP TABLE fund_daily AS SELECT code,current_date-i trade_date,1 AS open,2 high,1 low,
        1.1256 AS close,100 AS volume,110 amount,CASE WHEN code<>'000004' THEN 1 END nav,current_date-i nav_date,
        CASE WHEN code='000003' THEN 'suspended' END suspension_status,'confirmed' nav_type,100 float_share,
        100 total_share,NULL::numeric premium_rate,2 turnover_rate,0 change_pct,'excluded' fetch_batch_id
        FROM fund_info CROSS JOIN generate_series(0,8) i WHERE code<>'000001' OR i=8;
    DELETE FROM fund_daily WHERE code='000007';
    UPDATE fund_daily SET close=NULL WHERE code='000008';
    CREATE TEMP TABLE fund_snapshot AS SELECT DISTINCT ON (code) code,name,fund_type,market,trade_date,close,nav,
        premium_rate,turnover_rate,change_pct,amount,volume,float_share,suspension_status,
        coalesce(suspension_status='suspended',false) is_suspended,aum,purchase_status
        FROM fund_info LEFT JOIN (SELECT * FROM fund_daily WHERE close IS NOT NULL) d USING(code) LEFT JOIN fund_fee USING(code) ORDER BY code,trade_date DESC;
    ").execute(&mut src).await?;
    for mismatch in [false, true] {
        if mismatch {
            sqlx::raw_sql("UPDATE fund_snapshot SET close=3 WHERE code='000001'")
                .execute(&mut src)
                .await?;
        }
        sqlx::raw_sql(&format!("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY;{SETTINGS} SET LOCAL search_path=pg_temp;")).execute(&mut src).await?;
        sqlx::raw_sql(&format!("BEGIN;{SETTINGS} CREATE SCHEMA closing_synthetic; SET LOCAL search_path=closing_synthetic;")).execute(&mut dst).await?;
        let begin = std::time::Instant::now();
        let result = transfer(&mut src, &mut dst, 7).await;
        println!("transfer elapsed {:?}", begin.elapsed());
        if mismatch {
            assert_eq!(result.unwrap_err().to_string(), "mismatch")
        } else {
            result?;
            assert!(sqlx::query_scalar::<_,bool>("SELECT count(*)=15387 AND bool_and(fetch_batch_id IS NULL AND (close=1.1256 OR close IS NULL)) FROM fund_daily").fetch_one(&mut dst).await?);
            assert_eq!(sqlx::query_scalar::<_,i64>("SELECT count(*) FROM fund_snapshot JOIN fund_category c USING(code)
                WHERE c.category='LOF' AND NOT is_suspended AND purchase_status IS DISTINCT FROM 'suspended'
                AND nav>0 AND close>0").fetch_one(&mut dst).await?,495);
            assert!(sqlx::query_scalar::<_,bool>("SELECT count(*)=2200 AND count(*) FILTER(WHERE trade_date IS NULL AND close IS NULL)=2
                AND count(*) FILTER(WHERE f.code IS NULL)=1 AND count(*) FILTER(WHERE f.code IS NOT NULL AND purchase_fee_rate IS NULL)=1
                FROM fund_snapshot s LEFT JOIN fund_fee f USING(code)").fetch_one(&mut dst).await?);
            assert!(
                sqlx::query_scalar::<_, bool>(
                    "SELECT count(*)=7 AND bool_and(code='000008' AND close IS NULL)
                FROM fund_daily WHERE code IN ('000007','000008')"
                )
                .fetch_one(&mut dst)
                .await?
            );
        }
        sqlx::raw_sql("ROLLBACK").execute(&mut src).await?;
        sqlx::raw_sql("ROLLBACK").execute(&mut dst).await?;
    }
    Ok(())
}
