#include "jkc/ingest/info.hpp"
#include "jkc/ingest/trade.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>

namespace jkc::ingest {
namespace {
using std::string;
constexpr auto rotation = "lane IN ('priority','rotation','retry')";
string lane_clause(const Job& j) {
    if (j.kind=="holdings") return "lane='holdings'";
    if (j.kind=="repair") return "lane='repair'";
    if (j.kind=="info") return rotation;
    throw std::invalid_argument("invalid_info_kind");
}
void plan_info(Context& ctx,const Job& j) {
    auto db=ctx.pool.acquire();
    Transaction tx(db);
    fence(db,j,ctx.now());
    auto found=db.exec("SELECT 1 FROM jkc_ingest_info WHERE day=$1 AND "+lane_clause(j)+" LIMIT 1",{j.day});
    if (!found.empty()) {
        writer_fence(db,j.writer_epoch,j.archive_enabled);tx.commit();return;
    }
    auto rows=db.exec(R"(
        WITH days AS (SELECT trade_date FROM trade_calendar WHERE is_trading AND trade_date<=$1::date
                      ORDER BY trade_date DESC LIMIT 6),
        roster AS (SELECT DISTINCT code FROM fund_category WHERE category IN ('LOF','ETF'))
        SELECT r.code, f.name ~ '[^[:space:]]' AS named,
          EXISTS(SELECT FROM jkc_ingest_issue i WHERE i.kind='archive' AND i.source='name'
                AND i.day BETWEEN $1::date-7 AND $1::date
                AND i.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
                AND i.code=r.code AND i.resolved_at IS NULL) AS missing,
          (EXISTS(SELECT FROM jkc_ingest_addition a WHERE a.code=r.code AND a.day=$1::date)
           OR EXISTS(SELECT FROM fund_daily d JOIN days USING(trade_date) WHERE d.code=r.code
              AND d.volume>0 AND )"+dated_trade_sql+R"(
              AND d.data_source IN ('tencent_kline','akshare','qt_close','eastmoney_kline'))) AS active
        FROM roster r LEFT JOIN fund_info f ON f.code=r.code
        LEFT JOIN jkc_ingest_listing l ON l.code=r.code
        WHERE (l.listed_on IS NULL OR l.listed_on<=$1::date)
          AND coalesce(f.fund_type,'') NOT LIKE '货币%' AND coalesce(f.name,'') NOT LIKE '%货币%'
        ORDER BY r.code
    )",{j.day});
    if (rows.empty()) throw FeedError("empty_info_roster");
    std::vector<string> codes,urgent,failed;
    std::vector<InfoPick> plan;
    for (std::size_t i=0;i<rows.size();++i) {
        auto c=rows.get(i,"code");
        fund_market(c);
        codes.push_back(c);
        bool missing=rows.get(i,"missing")=="t" && rows.maybe(i,"named")!="t";
        if (j.kind=="holdings") plan.push_back({c,"holdings"});
        else if (j.kind=="repair" && missing && plan.size()<150) plan.push_back({c,"repair"});
        else if (missing) urgent.push_back(c);
    }
    if (j.kind=="info") {
        for (std::size_t i=0;i<rows.size();++i)
            if (rows.maybe(i,"named")!="t" && rows.get(i,"active")=="t")
                urgent.push_back(rows.get(i,"code"));
        auto backlog=db.exec(R"(
            SELECT code FROM jkc_ingest_issue WHERE kind IN ('info','repair')
              AND day<$1 AND resolved_at IS NULL GROUP BY code ORDER BY min(day),code
        )",{j.day});
        for (std::size_t i=0;i<backlog.size();++i) failed.push_back(backlog.get(i,"code"));
        auto cursor=db.exec(R"(
            SELECT code FROM jkc_ingest_info WHERE lane='rotation' AND day<$1 AND attempts>0
            ORDER BY day DESC,position DESC LIMIT 1
        )",{j.day});
        plan=info_rotation(codes,cursor.empty() ? "" : cursor.get(0,"code"),urgent,failed);
    }
    Json payload=Json::array();
    int n=0;
    for (auto& pick:plan) payload.push_back({{"code",pick.code},{"pos",n++},{"lane",pick.lane}});
    db.exec(R"(
        INSERT INTO jkc_ingest_info(day,code,position,lane,basic,fee,holdings)
        SELECT $1,code,pos,lane,
            CASE WHEN lane='holdings' THEN 'skip' ELSE 'pending' END,
            CASE WHEN lane IN ('repair','holdings') THEN 'skip' ELSE 'pending' END,
            CASE WHEN lane='repair' THEN 'skip' ELSE 'pending' END
        FROM jsonb_to_recordset($2::jsonb) x(code text,pos integer,lane text)
        ON CONFLICT DO NOTHING
    )",{j.day,payload.dump()});
    fence(db,j,ctx.now());
    tx.commit();
}
struct Pending {
    string code,lane,category;
    bool named;
    string basic,fee,holding;
};
bool due(const string& state) { return state=="pending" || state=="failed"; }

std::vector<Pending> load(Context& ctx, const Job& j) {
    auto db=ctx.pool.acquire();
    auto rows=db.exec(string(R"(
        SELECT p.code,p.lane,p.basic,p.fee,p.holdings,coalesce(f.name ~ '[^[:space:]]',false) AS named,
            (SELECT CASE WHEN count(*)=1 THEN min(category) END FROM fund_category c
              WHERE c.code=p.code AND category IN ('LOF','ETF')) AS category
        FROM jkc_ingest_info p LEFT JOIN fund_info f USING(code)
        WHERE day=$1 AND attempts<3 AND
          (basic IN ('pending','failed') OR fee IN ('pending','failed') OR holdings IN ('pending','failed'))
          AND )")+lane_clause(j)+" ORDER BY p.position",{j.day});
    std::vector<Pending> pending;
    for (std::size_t i=0;i<rows.size();++i)
        pending.push_back({rows.get(i,"code"),rows.get(i,"lane"),rows.maybe(i,"category").value_or(""),
            rows.get(i,"named")=="t",rows.get(i,"basic"),rows.get(i,"fee"),rows.get(i,"holdings")});
    return pending;
}

bool save_basic(Connection& db, const Pending& p, const Json& record) {
    // Only fill a blank verified identity. Never import an inception date as a listing date.
    auto rows=db.exec(R"(
        INSERT INTO fund_info(code,name,market,fund_type,index_code,aum,listing_date,
                              redeem_days,qdii_quota_status,updated_at)
        SELECT $1::varchar(6),$2::jsonb->>'name',$2::jsonb->>'market',left($2::jsonb->>'fund_type',20),
            $2::jsonb->>'index_code',($2::jsonb->>'aum')::numeric,NULL,NULL,NULL,clock_timestamp()
        WHERE EXISTS(SELECT FROM fund_category WHERE code=$1 AND category=$3)
            AND NOT EXISTS(SELECT FROM fund_category WHERE code=$1 AND category IN ('LOF','ETF') AND category<>$3)
        ON CONFLICT(code) DO UPDATE SET name=excluded.name,updated_at=clock_timestamp()
        WHERE fund_info.name !~ '[^[:space:]]' AND fund_info.market=excluded.market
        RETURNING code
    )",{p.code,record.dump(),p.category});
    if (rows.empty()) return false;
    auto check=db.exec(R"(
        SELECT 1 FROM fund_info WHERE code=$1 AND name=$2 AND market=$3
    )",{p.code,record.at("name").get<string>(),fund_market(p.code)});
    if (check.empty()) throw FeedError("info_readback");
    if (record.contains("inception_date"))
        db.exec(R"(
            INSERT INTO jkc_ingest_listing(code,inception_date)
            VALUES($1,$2) ON CONFLICT(code) DO UPDATE SET inception_date=excluded.inception_date
            WHERE jkc_ingest_listing.inception_date IS NULL
        )",{p.code,record.at("inception_date").get<string>()});
    return true;
}

void save_fee(Connection& db,const Job& j,const string& code,Json fee,Second observed) {
    if (fee.contains("redeem_days")) {
        db.exec("UPDATE fund_info SET redeem_days=$2::integer WHERE code=$1 AND redeem_days IS NULL",
                {code,fee.at("redeem_days").dump()});
        fee.erase("redeem_days");
    }
    if (fee.empty()) return;
    // Save the pre-migration field values before invalidating a legacy scalar.
    // These are operational snapshots only, not measured historical charges.
    if ((fee.contains("purchase_fee_terms") && !fee.contains("purchase_fee_rate")) ||
        (fee.contains("redemption_fee_terms") && !fee.contains("redemption_fee_rate"))) {
        db.exec(R"(
            WITH previous AS MATERIALIZED (
              SELECT jsonb_build_object('purchase_fee_rate',purchase_fee_rate,
                  'redemption_fee_rate',redemption_fee_rate,'prior_fetched_at',fetched_at) AS val
              FROM fund_fee WHERE code=$1 AND (
                 (purchase_fee_rate IS NOT NULL AND $2::jsonb ? 'purchase_fee_terms'
                      AND NOT ($2::jsonb ? 'purchase_fee_rate')) OR
                 (redemption_fee_rate IS NOT NULL AND $2::jsonb ? 'redemption_fee_terms'
                      AND NOT ($2::jsonb ? 'redemption_fee_rate'))) FOR UPDATE
            )
            INSERT INTO jkc_ingest_fact(day,kind,code,source,source_version,observed_at,
                quality,unit,batch_id,digest,value)
            SELECT $3,'fee_before',$1,'fund_fee','unverified-snapshot-v1',clock_timestamp(),
                'missing','percent',$4,encode(sha256(convert_to(val::text,'UTF8')),'hex'),val
            FROM previous ON CONFLICT(day,kind,code,batch_id) DO NOTHING
        )",{code,fee.dump(),j.day,j.batch_id()});
    }
    auto row=db.exec(R"(
        INSERT INTO fund_fee(code,purchase_fee_rate,redemption_fee_rate,purchase_limit,
                             purchase_status,redeem_status,fetched_at)
        SELECT $1,($2::jsonb->>'purchase_fee_rate')::numeric,($2::jsonb->>'redemption_fee_rate')::numeric,
               ($2::jsonb->>'purchase_limit')::numeric,$2::jsonb->>'purchase_status',
               $2::jsonb->>'redeem_status',to_timestamp($3::bigint)
        ON CONFLICT(code) DO UPDATE SET
          purchase_fee_rate=CASE WHEN $2::jsonb ? 'purchase_fee_terms' THEN excluded.purchase_fee_rate
                              ELSE fund_fee.purchase_fee_rate END,
          redemption_fee_rate=CASE WHEN $2::jsonb ? 'redemption_fee_terms' THEN excluded.redemption_fee_rate
                              ELSE fund_fee.redemption_fee_rate END,
          purchase_limit=CASE WHEN $2::jsonb ? 'purchase_limit' THEN excluded.purchase_limit
                              ELSE fund_fee.purchase_limit END,
          purchase_status=CASE WHEN fund_fee.fetched_at>=excluded.fetched_at THEN fund_fee.purchase_status
                              ELSE coalesce(excluded.purchase_status,fund_fee.purchase_status) END,
          redeem_status=CASE WHEN fund_fee.fetched_at>=excluded.fetched_at THEN fund_fee.redeem_status
                              ELSE coalesce(excluded.redeem_status,fund_fee.redeem_status) END,
          fetched_at=greatest(excluded.fetched_at,fund_fee.fetched_at)
        RETURNING (NOT ($2::jsonb ? 'purchase_fee_terms') OR
                    purchase_fee_rate IS NOT DISTINCT FROM ($2::jsonb->>'purchase_fee_rate')::numeric)
              AND (NOT ($2::jsonb ? 'redemption_fee_terms') OR
                    redemption_fee_rate IS NOT DISTINCT FROM ($2::jsonb->>'redemption_fee_rate')::numeric) AS checked
    )",{code,fee.dump(),std::to_string(observed)});
    if (row.size()!=1 || row.get(0,"checked")!="t") throw FeedError("fee_readback");
}
// Store only new public field values. An identical refresh does not erase the
// first known availability or turn a late disclosure into a historical fact.
void profile_fact(Connection& db,const Job& j,const string& code,const string& source,
                  const Json& data,const string& hash,Second observed) {
    auto day=source=="holdings"?data.at("report_date").get<string>():j.day;
    auto unit=source=="holdings"?"weight_pct/shares_10k":source=="fee"?"percent/CNY":"public_profile";
    db.exec(R"(
        WITH prior AS (
            SELECT id,value FROM jkc_ingest_fact WHERE kind=$2 AND code=$3 ORDER BY id DESC LIMIT 1
        )
        INSERT INTO jkc_ingest_fact(day,kind,code,source,source_version,observed_at,quality,unit,
                                     batch_id,digest,value,prior_id)
        SELECT $1,$2,$3,'eastmoney_f10','f10-v1',to_timestamp($4::bigint),'measured',$5,$6,$7,$8::jsonb,
               (SELECT id FROM prior)
         WHERE NOT EXISTS(SELECT FROM prior WHERE value=$8::jsonb)
        ON CONFLICT(day,kind,code,batch_id) DO NOTHING
    )",{day,source,code,std::to_string(observed),unit,j.batch_id(),hash,data.dump()});
}

bool save_holdings(Connection& db,const string& code,const Json& h) {
    auto result=db.exec(R"(
        INSERT INTO fund_holdings(code,quarter,report_date,holdings,updated_at)
        VALUES($1,$2,$3,$4,clock_timestamp())
        ON CONFLICT(code) DO UPDATE SET quarter=excluded.quarter,report_date=excluded.report_date,
            holdings=excluded.holdings,updated_at=excluded.updated_at
        WHERE (fund_holdings.report_date IS NULL OR fund_holdings.report_date<=excluded.report_date)
          AND (fund_holdings.quarter IS NULL OR fund_holdings.quarter!~'^[0-9]{4}Q[1-4]$'
            OR fund_holdings.quarter<=excluded.quarter)
        RETURNING code
    )",{code,h.at("quarter").get<string>(),h.at("report_date").get<string>(),h.at("holdings").dump()});
    if (result.empty()) return false;
    const auto report=h.at("report_date").get<string>();
    const auto body=h.at("holdings").dump();
    // Reconcile the disclosed portfolio and the lookup tables in the same
    // transaction. Never promote the old guessed quarter-start mappings.
    auto synced=db.exec(R"(
        WITH positions AS (
          SELECT code,name,pct FROM jsonb_to_recordset($3::jsonb) x(code text,name text,pct numeric)
        ), master AS (
          INSERT INTO asset_master(code,name,market,asset_type,updated_at)
          SELECT code,name,
            CASE WHEN code ~ '^[0-9]{5}$' THEN 'HK'
                 WHEN code ~ '^[A-Z]{2,5}$' THEN 'US'
                 WHEN code ~ '^(920|4|8)' THEN 'BJ'
                 WHEN code ~ '^[56]' THEN 'SH' ELSE 'SZ' END,
            'stock',clock_timestamp()
          FROM positions ORDER BY code
          ON CONFLICT(code) DO UPDATE SET name=excluded.name,market=excluded.market,
              asset_type=excluded.asset_type,updated_at=excluded.updated_at
            WHERE (asset_master.asset_type IS NULL OR asset_master.asset_type='stock')
              AND (asset_master.name,asset_master.market,asset_master.asset_type) IS DISTINCT FROM
                  (excluded.name,excluded.market,excluded.asset_type)
        ), superseded AS (
          DELETE FROM fund_asset_map m WHERE m.fund_code=$1 AND m.report_date=$2::date
            AND NOT EXISTS(SELECT FROM positions p WHERE p.code=m.asset_code)
        )
        INSERT INTO fund_asset_map(fund_code,asset_code,report_date,weight)
        SELECT $1,code,$2,pct FROM positions ORDER BY code
        ON CONFLICT(fund_code,asset_code,report_date) DO UPDATE SET weight=excluded.weight
          WHERE fund_asset_map.weight IS DISTINCT FROM excluded.weight
    )",{code,report,body});
    (void)synced;
    auto check=db.exec("SELECT 1 FROM fund_holdings WHERE code=$1 AND holdings=$2::jsonb AND report_date=$3",
                 {code,h.at("holdings").dump(),h.at("report_date").get<string>()});
    auto mapping=db.exec(R"(
        SELECT FROM fund_asset_map m JOIN asset_master a ON a.code=m.asset_code
        JOIN jsonb_to_recordset($3::jsonb) p(code text,pct numeric) ON p.code=m.asset_code
        WHERE m.fund_code=$1 AND m.report_date=$2 AND a.asset_type='stock'
          AND m.weight=round(p.pct,4)
    )",{code,report,body});
    if (check.empty() || mapping.size()!=h.at("holdings").size()) throw FeedError("holdings_readback");
    return true;
}

void record_status(Connection& db,const Job& j,const Pending& p,const string& source,const string& state) {
    if (state=="failed") issue(db,j,p.code,source,"unavailable");
    else if (state!="skip") db.exec(R"(
        UPDATE jkc_ingest_issue SET resolved_at=clock_timestamp()
        WHERE kind IN ('info','repair','holdings') AND code=$1 AND source=$2 AND resolved_at IS NULL
    )",{p.code,source});
}

void one(Context& ctx,const Job& j,Pending p) {
    Json basic,fee,holdings;
    string fee_hash,holding_hash;
    Second basic_at=0,fee_at=0,holding_at=0;
    if (due(p.basic)) {
        if (p.named) p.basic="existing";
        else {
            p.basic="failed";
            if (!p.category.empty()) {
                try {
                    auto raw=ctx.fetch(j,Feed::basic,p.code,15000);
                    basic_at=ctx.now();
                    basic=basic_fields(parse_basic(p.code,p.category,raw),j.day);
                } catch (const std::exception&) {}
            }
        }
    }
    if (due(p.fee)) {
        p.fee="failed";
        try {
            auto raw=ctx.fetch(j,Feed::fee,p.code,15000);
            fee_at=ctx.now();
            fee_hash=sha256(raw);
            fee=parse_fee(raw,p.code);
        } catch (const std::exception&) {}
    }
    if (due(p.holding)) {
        p.holding="failed";
        try {
            auto raw=ctx.fetch(j,Feed::holdings,p.code,15000);
            holding_at=ctx.now();
            holding_hash=sha256(raw);
            holdings=parse_holdings(raw,j.day,p.code);
        }
        catch (const std::exception&) {}
    }
    auto db=ctx.pool.acquire();
    Transaction tx(db);
    fence(db,j,ctx.now());
    if (!basic.is_null()) {
        if (save_basic(db,p,basic)) {
            p.basic="ok";
            profile_fact(db,j,p.code,"basic",basic,basic.at("hash").get<string>(),basic_at);
        }
        else if (!db.exec("SELECT FROM fund_info WHERE code=$1 AND name ~ '[^[:space:]]'",{p.code}).empty())
            p.basic="existing";
    }
    if (!fee.is_null()) {
        save_fee(db,j,p.code,fee,fee_at);
        bool both=fee.contains("purchase_fee_rate") && fee.contains("redemption_fee_rate");
        bool disclosed=fee.contains("purchase_fee_terms") && fee.contains("redemption_fee_terms");
        p.fee=both?"ok":disclosed?"tiered":"incomplete";
        profile_fact(db,j,p.code,"fee",fee,fee_hash,fee_at);
    }
    if (!holdings.is_null()) {
        p.holding=holdings.at("status").get<string>();
        if (p.holding=="ok" || p.holding=="empty") {
            if (save_holdings(db,p.code,holdings))
                profile_fact(db,j,p.code,"holdings",holdings,holding_hash,holding_at);
            else p.holding="superseded";
        }
    }
    record_status(db,j,p,"basic",p.basic);
    record_status(db,j,p,"fee",p.fee);
    record_status(db,j,p,"holdings",p.holding);
    auto affected=db.exec(R"(
        UPDATE jkc_ingest_info SET basic=$4,fee=$5,holdings=$6,attempts=attempts+1,
          source_hash=coalesce($7,source_hash),updated_at=clock_timestamp()
        WHERE day=$1 AND code=$2 AND lane=$3 AND attempts<3
    )",{j.day,p.code,p.lane,p.basic,p.fee,p.holding,
        basic.is_null()? std::nullopt:std::optional<string>(basic.at("hash").get<string>())});
    if (affected.affected()!=1) throw FeedError("info_progress");
    fence(db,j,ctx.now());
    tx.commit();
}
} // namespace

Json inspect_info(Pool& pool,const string& day,const std::vector<string>& codes) {
    if (!iso_day(day) || codes.size()>500 || !std::all_of(codes.begin(),codes.end(),valid_code))
        throw std::invalid_argument("invalid_info_query");
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION READ ONLY");
    auto rows=db.exec(R"(
        WITH roster AS (SELECT DISTINCT code FROM fund_category WHERE category IN ('LOF','ETF'))
        SELECT r.code,coalesce(f.name ~ '[^[:space:]]',false) AS named,
          coalesce(d.volume>0 AND )"+dated_trade_sql+R"( AND
          d.data_source IN ('qt_close','tencent_kline','akshare','eastmoney_kline'),false) AS priced
        FROM roster r LEFT JOIN fund_info f USING(code)
        LEFT JOIN fund_daily d ON d.code=r.code AND d.trade_date=$1
        WHERE $2::jsonb='[]'::jsonb OR $2::jsonb ? r.code::text ORDER BY r.code
    )",{day,Json(codes).dump()});
    Json result={{"day",day},{"existing",Json::array()},{"missing",Json::array()},{"priced_missing",0}};
    int priced=0;
    for (std::size_t i=0;i<rows.size();++i) {
        bool named=rows.get(i,"named")=="t";
        result[named?"existing":"missing"].push_back(rows.get(i,"code"));
        if (!named && rows.get(i,"priced")=="t") ++priced;
    }
    result["priced_missing"]=priced;
    tx.commit();
    return result;
}

Outcome run_info(Context& ctx,const Job& j) {
    plan_info(ctx,j);
    auto pending=load(ctx,j);
    for (std::size_t i=0;i<pending.size();++i) {
        if (ctx.source.blocked(Feed::basic,ctx.now())) break;
        if (ctx.stopping() || ctx.now()>=j.deadline) throw FeedError("deadline");
        if (i) ctx.source.pause(2000);
        one(ctx,j,pending[i]);
    }
    auto db=ctx.pool.acquire();
    auto rows=db.exec(string(R"(
        SELECT count(*) n,count(*) FILTER (WHERE basic='ok') basic,
               count(*) FILTER (WHERE basic='existing') existing,
               count(*) FILTER (WHERE fee IN ('ok','incomplete','tiered')) fee,
               count(*) FILTER (WHERE fee='ok') fee_scalar,
               count(*) FILTER (WHERE fee='tiered') fee_tiered,
               count(*) FILTER (WHERE fee='incomplete') fee_incomplete,
               count(*) FILTER (WHERE holdings IN ('empty','ok')) holdings,
               count(*) FILTER (WHERE holdings='undisclosed') undisclosed,
               count(*) FILTER (WHERE holdings='superseded') superseded,
               count(*) FILTER (WHERE basic IN ('failed','pending') OR fee IN ('failed','pending')
                    OR holdings IN ('failed','pending')) failed
        FROM jkc_ingest_info WHERE day=$1 AND )")+lane_clause(j),{j.day});
    Json counts=Json::object();
    for (auto key:{"n","basic","existing","fee","fee_scalar","fee_tiered","fee_incomplete","holdings","undisclosed","superseded","failed"})
        counts[key]=std::stoi(rows.get(0,key));
    bool retry=counts["failed"]!=0;
    bool partial=retry || counts["fee_incomplete"]!=0;
    bool blocked=ctx.source.blocked(Feed::basic,ctx.now());
    counts["blocked_sources"]=int(blocked);
    return {partial?"partial":"complete",counts,retry && !blocked};
}
} // namespace jkc::ingest
