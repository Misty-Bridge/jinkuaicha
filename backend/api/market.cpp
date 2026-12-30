#include "market.hpp"
#include "jkc/price_evidence.hpp"
#include "sql.hpp"
#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdlib>

namespace jkc::api {
const Json& field(const Json& row,const char* key) {
    static const Json null;
    auto it=row.find(key);
    return it==row.end()?null:*it;
}
bool finite_number(const Json& v) {
    return v.is_number() && std::isfinite(v.get<double>());
}
bool positive(const Json& v) { return finite_number(v) && v.get<double>()>0; }
Json rounded(double n,int precision) {
    const auto scale=std::pow(10.,precision);
    const auto val=std::round(n*scale)/scale;
    return std::isfinite(val)?Json(val):Json(nullptr);
}
Json premium(const Json& price,const Json& nav) {
    if (!positive(price) || !positive(nav)) return nullptr;
    // Source prices/NAV use four decimal places. Round the scaled percentage
    // half away from zero, including exact ties.
    const auto p=std::round(price.get<double>()*10000.);
    const auto n=std::round(nav.get<double>()*10000.);
    if (!n || p<=0) return nullptr;
    const long double diff=(static_cast<long double>(p)-n)*1000000.L;
    return static_cast<double>(std::round(diff/n)/10000.L);
}
namespace {
std::string text(const Json& obj,const char* key) {
    const auto& v=field(obj,key);
    return v.is_string()?v.get<std::string>():std::string{};
}
std::string basis(const std::string& source) {
    if (source=="fallback") return "fallback";
    if (source=="复权" || source.find("qfq")!=std::string::npos || source.find("hfq")!=std::string::npos ||
        source.find("前复权")!=std::string::npos || source.find("后复权")!=std::string::npos) return "adjusted";
    auto letter=[](char c){return 'a'<=c && c<='z';};
    for (std::size_t x=source.find("adjusted"); x!=std::string::npos; x=source.find("adjusted",x+8))
        if ((x==0 || !letter(source[x-1])) && (x+8==source.size() || !letter(source[x+8]))) return "adjusted";
    return "stored";
}
}
bool stored_price(const Json& r) {
    return trade::priced(trade::inspect(r)) && basis(trade::source(r))=="stored";
}
// Evidence timestamps are normalized by ingestion to explicit Beijing time.
// Compare fractions at microsecond precision, never silently assume a time zone.
constexpr long long second=1000000;
long long clock_us(std::string_view t,std::string_view day) {
    if (t.size()<25 || t.size()>32 || !t.ends_with("+08:00") || t.substr(0,10)!=day ||
        t[10]!='T' || t[13]!=':' || t[16]!=':') return -1;
    auto part=[&](int i) {
        if (t[i]<'0'||t[i]>'9'||t[i+1]<'0'||t[i+1]>'9') return 100;
        return 10*(t[i]-'0')+t[i+1]-'0';
    };
    int h=part(11),m=part(14),s=part(17);
    if (h>23 || m>59 || s>59) return -1;
    long long value=(h*3600+m*60+s)*second;
    if (t.size()>25) {
        if (t.size()==26 || t[19]!='.') return -1;
        long long factor=second/10;
        for (std::size_t i=20;i<t.size()-6;++i,factor/=10) {
            if (t[i]<'0' || t[i]>'9') return -1;
            value+=(t[i]-'0')*factor;
        }
    }
    return value;
}
const std::string& release_pin() {
    static const auto pin=[] {
        const char* raw=std::getenv("JKC_MARKET_CUTOVER_SHA256");
        if (!raw) return std::string{};
        std::string value(raw);
        if (value.size()!=64 || value.find_first_not_of("0123456789abcdef")!=std::string::npos)
            throw std::invalid_argument("invalid market release pin");
        return value;
    }();
    return pin;
}
Market::Market(Pool& pool):pool_(pool) { (void)release_pin(); validate_calendar_policy(); }

namespace {
// Snapshot times and calendar decisions share the same PG transaction.
// Before the bell today's wall date and the last priced day normally differ.
// Cap even on holidays or a replica without a reusable MVCC visibility token.
Visibility visibility(const Result& clock,const std::string& now) {
    Visibility result;
    result.date=now.substr(0,10);
    result.since=clock_us(now,result.date);
    if (result.since<0) throw Error(503,"行情时间不可用");
    if (auto token=clock.maybe(0,"visible")) result.token=*token;
    for (auto boundary:{33900,34200,41400,43200,46800,54000,54600,57600,58200,86400})
        if (result.since<boundary*second) {
            result.before=boundary*second;
            break;
        }
    return result;
}
bool reusable(const Board& board,const Visibility& current,const std::string& day) {
    const auto& old=board.visibility;
    return !current.token.empty() && current.token==old.token && current.date==old.date &&
        field(board.meta,"latest_trading_date")==day &&
        current.since>=old.since && current.since<old.before &&
        current.created-old.created<std::chrono::seconds(30);
}
struct Quotes {
    Json rows=Json::object();
    Json source;
    Json batch;
    bool realtime=false;
};
Quotes accepted(Connection& db,const std::string& day,const std::string& now,Visibility& cache) {
    const auto today=now.substr(0,10);
    const auto time=clock_us(now,today);
    const bool live=day==today && time>=34200*second && time<54000*second;
    auto batch=db.exec(R"SQL(
        SELECT payload AS quotes,meta,batch_id,
               to_char(generated_at,'YYYY-MM-DD"T"HH24:MI:SS.US"+08:00"') AS row_time
        FROM public.jkc_market_release
        WHERE day=$1 AND phase=$2 AND ($3::text='' OR packet_sha256=$3)
    )SQL",{day,live?"intraday":"closing",release_pin()});
    if (batch.size()!=1) return {};
    auto rows=batch.json(0,"quotes");
    const auto meta=batch.json(0,"meta");
    const auto stamp=clock_us(text(meta,"generated_at"),day);
    const auto id=batch.get(0,"batch_id");
    if (stamp<0 || stamp!=clock_us(batch.get(0,"row_time"),day) || (today==day && stamp>time) || id.empty() || text(meta,"batch_id")!=id ||
        text(meta,"phase")!=(live?"intraday":"closing") || text(meta,"trade_date")!=day ||
        field(meta,"count")!=rows.size() || !rows.is_object() || rows.empty() || rows.size()>10000)
        return {};
    const auto anchor=live && time>=41400*second && time<46800*second ? 41400*second : time;
    Quotes result;
    long long latest=-1;
    for (auto& [code,q]:rows.items()) {
        if (!fund_code(code) || !q.is_object() || field(q,"code")!=code ||
            field(q,"trade_date")!=day || field(q,"batch_id")!=id) return {};
        const auto ts=clock_us(text(q,"timestamp"),day);
        if (ts<0 || ts>stamp+30*second) continue;
        if (today==day && ts>time) {
            cache.before=std::min(cache.before,ts);
            continue;
        }
        if (live) {
            if (!((ts>=33900*second && ts<=41400*second) ||
                  (ts>=46800*second && ts<54000*second)) || anchor-ts>360*second) continue;
            if (time<41400*second || time>=46800*second) cache.before=std::min(cache.before,ts+360*second+1);
        } else if (ts<54000*second || ts>54600*second) continue;
        // One bad instrument cannot invalidate its batch peers or advance
        // the batch's last usable source time.
        const auto evidence=trade::inspect(q,true);
        if (evidence==trade::Evidence::conflict || evidence==trade::Evidence::missing) continue;
        if (evidence==trade::Evidence::rounded) q["realtime_amount"]=nullptr;
        if (ts>latest) {
            latest=ts;
            result.source=q.at("timestamp");
        }
        result.rows[code]=std::move(q);
    }
    result.realtime=live;
    if (!result.rows.empty()) result.batch=id;
    return result;
}

void normalize(Json& row,const Quotes& quotes,const std::string& day) {
    // A negative, non-finite or contradictory observation must not turn
    // into a legitimate old bar with unmeasured volume or turnover.
    const auto evidence=trade::inspect(row);
    if (evidence==trade::Evidence::rounded) row["amount"]=nullptr;
    for (auto key:{"close","nav","latest_nav","aum","amount","volume","turnover_rate","change_pct",
                   "float_share","avg_premium_3d","purchase_limit","purchase_fee_rate","redemption_fee_rate"})
        if (!finite_number(row[key])) row[key]=nullptr;
    const auto date=text(row,"trade_date");
    row["price_basis"]=basis(trade::source(row));
    if (!trade::priced(evidence) || row.at("price_basis")!="stored") {
        if (row.at("price_basis")=="stored" && evidence==trade::Evidence::reference) {
            row["reference_price"]=row["close"];
            row["reference_date"]=date;
        }
        row["close"]=nullptr;
    }
    for (auto key:{"amount","volume","float_share","turnover_rate","aum"})
        if (!row[key].is_null() && row[key]<0) row[key]=nullptr;
    if (row["nav_type"]!="confirmed" || !positive(row["nav"]) || text(row,"nav_date").empty() ||
        text(row,"nav_date")>date) {
        row["nav"]=nullptr;
        row["nav_date"]=nullptr;
    }
    if (!positive(row["latest_nav"]) || text(row,"latest_nav_date").empty()) {
        row["latest_nav"]=nullptr;
        row["latest_nav_date"]=nullptr;
    }
    std::string pd=positive(row["close"])?date:"";
    row["price_time"]=nullptr;
    row["realtime_price"]=nullptr;
    row["price"]=row["close"];
    const auto quote=quotes.rows.find(row.at("code").get_ref<const std::string&>());
    if (quote!=quotes.rows.end() && pd!=day &&
        !(date==day && evidence==trade::Evidence::conflict)) {
        const auto& q=*quote;
        row["batch_id"]=quotes.batch;
        const bool halt=field(q,"is_suspended")==true || field(q,"suspension_status")=="suspended";
        const bool traded=positive(field(q,"volume")) && positive(field(q,"realtime_price")) && !halt;
        row["suspension_status"]=halt?"suspended":
            (traded && field(q,"suspension_status")=="trading" && field(q,"is_suspended")==false?"trading":"unknown");
        row["volume"]=finite_number(field(q,"volume"))?field(q,"volume"):Json(nullptr);
        row["amount"]=finite_number(field(q,"realtime_amount")) && field(q,"realtime_amount")>=0?
            field(q,"realtime_amount"):Json(nullptr);
        if (row["volume"]<0) row["volume"]=nullptr;
        if (traded) {
            pd=day;
            row["price_time"]=q.at("timestamp");
            row["price_source"]=field(q,"fetch_source");
            row["price_basis"]="quote";
            row["realtime_price"]=q.at("realtime_price");
            row["price"]=row["realtime_price"];
            row["realtime_amount"]=row["amount"];
            row["reference_price"]=nullptr;
            for (auto k:{"open","high","low","change_pct","turnover_rate","limit_up","limit_down","volume_ratio",
                         "float_market_cap","total_market_cap","amplitude","prev_close"})
                row[k]=finite_number(field(q,k))?field(q,k):Json(nullptr);
            if (positive(field(q,"float_share"))) row["float_share"]=q.at("float_share");
        } else if (positive(field(q,"realtime_price"))) {
            row["reference_price"]=q.at("realtime_price");
            row["reference_date"]=day;
            row["reference_time"]=q.at("timestamp");
        }
    } else if (date!=day || (!positive(row["price"]) && row["suspension_status"]!="suspended")) {
        row["suspension_status"]="unknown";
    }
    if (!pd.empty() && positive(row["latest_nav"]) && text(row,"latest_nav_date")<=pd &&
        text(row,"latest_nav_date")>=text(row,"nav_date")) {
        row["nav"]=row.at("latest_nav");
        row["nav_date"]=row.at("latest_nav_date");
        row["nav_type"]="confirmed";
    }
    if (row["suspension_status"]=="suspended" && !pd.empty()) {
        row["reference_date"]=pd;
        row["reference_price"]=row["price"];
        row["close"]=nullptr;
        row["price"]=nullptr;
        row["price_time"]=nullptr;
        pd.clear();
    }
    row["price_date"]=pd.empty()?Json(nullptr):Json(pd);
    for (auto k:{"open","high","low"})
        if (pd.empty() || !positive(field(row,k))) row.erase(k);
    if (!positive(field(row,"total_share"))) row.erase("total_share");
    if (pd!=day) {
        const bool reference=text(row,"reference_date")==day;
        for (auto key:{"volume","amount"}) if (!reference || row[key]!=0) row[key]=nullptr;
        row["turnover_rate"]=nullptr;
        row["change_pct"]=nullptr;
    }
    const bool suspended=row["suspension_status"]=="suspended";
    const bool known=suspended || row["suspension_status"]=="trading";
    row["is_suspended"]=known?Json(suspended):Json(nullptr);
    row["status_unknown"]=!known;
    const auto nd=text(row,"nav_date");
    row["nav_lagged"]=!nd.empty() && !pd.empty() && nd<pd;
    const bool stale=pd!=day || nd.empty() || nd>pd || suspended;
    row["is_stale"]=stale;
    row["premium_rate"]=stale?Json(nullptr):premium(row["price"],row["nav"]);
    row["profit_premium_rate"]=row["premium_rate"];
    const auto& rate=row["premium_rate"];
    if (!rate.is_null()) {
        row["premium_status"]=rate>0?"溢价":rate<0?"折价":"平价";
        if (positive(row.at("realtime_price"))) row["realtime_premium"]=rate;
    } else row["premium_status"]=nullptr;
    const auto& status=row["purchase_status"];
    const auto& limit=row["purchase_limit"];
    row["can_purchase"]=nullptr;
    if (status=="suspended" || limit==0) row["can_purchase"]=false;
    else if ((status=="open" && limit.is_null()) ||
        ((status=="open" || status=="restricted") && positive(limit))) row["can_purchase"]=true;
    row["can_redeem"]=nullptr;
    if (row["redeem_status"]=="open") row["can_redeem"]=true;
    else if (row["redeem_status"]=="suspended") row["can_redeem"]=false;
    row["filter_amount"]=row["amount"];
    row["on_exchange_shares"]=row["float_share"];
    if (!positive(row["float_share"]) && positive(row["volume"]) && positive(row["turnover_rate"]))
        row["on_exchange_shares"]=rounded(row.at("volume").get<double>()/row.at("turnover_rate").get<double>(),2);
    row["change_amount"]=nullptr;
    if (positive(row["price"])) {
        const auto price=row["price"].get<double>();
        if (positive(field(row,"prev_close"))) row["change_amount"]=rounded(price-row.at("prev_close").get<double>());
        else if (finite_number(row["change_pct"]) && row["change_pct"]>-100)
            row["change_amount"]=rounded(price-price/(1+row["change_pct"].get<double>()/100));
    }
}
void overlay_estimates(Connection& db,Board& snapshot,const std::string& day,const std::string& now) {
    // The accepted cohort is atomic. Only expose public aggregate columns on
    // boards; holding-level detail remains a bounded, single-code lookup.
    if (day!=now.substr(0,10)) return;
    auto batch=db.exec(R"SQL(
        SELECT batch_id,meta,
          to_char(generated_at,'YYYY-MM-DD"T"HH24:MI:SS.US"+08:00"') AS row_time,
          (SELECT jsonb_object_agg(code,jsonb_build_object(
             'nav',v->'nav','nav_date',v->'nav_date','est_nav',v->'est_nav',
             'est_change_pct',v->'est_change_pct','coverage',v->'coverage','quality',v->'quality',
             'latest_source_at',v->'latest_source_at','earliest_source_at',v->'earliest_source_at',
             'generated_at',v->'generated_at')) FROM jsonb_each(payload) AS e(code,v)) AS items
        FROM public.jkc_market_release WHERE day=$1 AND phase='estimate'
          AND ($2::text='' OR packet_sha256=$2)
    )SQL",{day,release_pin()});
    if (batch.size()!=1) return;
    const auto meta=batch.json(0,"meta"),items=batch.json(0,"items");
    const auto stamp=text(meta,"generated_at");
    auto generated=clock_us(stamp,day);
    const auto time=clock_us(now,day);
    if (field(meta,"all_confirmed")!=false || text(meta,"trade_date")!=day ||
        text(meta,"source_version")!="holdings-qt-v1" || text(meta,"unit")!="CNY/percent" ||
        text(meta,"batch_id")!=batch.get(0,"batch_id") || !items.is_object() ||
        field(meta,"count")!=items.size() || generated<33900*second || generated>time ||
        generated!=clock_us(batch.get(0,"row_time"),day)) return;
    const auto anchor=time>=54000*second?54000*second:time>=41400*second && time<46800*second?
        41400*second:time;
    if (generated<anchor-360*second || (time>=46800*second && generated<46800*second) ||
        (time>=54000*second && generated<54000*second)) return;
    for (const auto& [code,e]:items.items()) {
        auto it=snapshot.funds.find(code);
        if (it==snapshot.funds.end()) continue;
        auto& r=it->second.data;
        const auto first=clock_us(text(e,"earliest_source_at"),day);
        const auto last=clock_us(text(e,"latest_source_at"),day);
        if (r.at("is_stale")!=false || r.at("nav_lagged")!=true || r.at("latest_nav_date")==day ||
            field(e,"generated_at")!=meta.at("generated_at") || field(e,"quality")!="estimated" ||
            field(e,"nav_date")!=field(meta,"nav_date") || field(e,"nav_date")!=r.at("nav_date") ||
            field(e,"nav")!=r.at("nav") || !positive(field(e,"est_nav")) ||
            !finite_number(field(e,"coverage")) || field(e,"coverage")<30 || field(e,"coverage")>100 ||
            !finite_number(field(e,"est_change_pct")) ||
            (field(e,"est_nav")==field(e,"nav") && field(e,"est_change_pct")==0) ||
            first<33900*second || last<first || last>generated+30*second ||
            first<anchor-360*second || last>58200*second ||
            (time>=46800*second && first<46800*second) ||
            (time>=54000*second && first<54000*second)) continue;
        if (last>time) {
            snapshot.visibility.before=std::min(snapshot.visibility.before,last);
            continue;
        }
        if (time<41400*second || (time>=46800*second && time<54000*second))
            snapshot.visibility.before=std::min(snapshot.visibility.before,
                                                 std::min(first,generated)+360*second+1);
        r["est_batch_id"]=meta.at("batch_id");
        r["est_nav"]=e.at("est_nav");
        r["est_change_pct"]=e.at("est_change_pct");
        r["est_coverage"]=e.at("coverage");
        r["est_nav_time"]=stamp.substr(11,5);
        r["est_generated_at"]=stamp;
        r["est_latest_source_at"]=e.at("latest_source_at");
        r["est_premium_rate"]=premium(r.at("price"),r.at("est_nav"));
        it->second.encoded=r.dump();
    }
}
using Instant=std::chrono::steady_clock::time_point;
void cap_expiry(Instant& expiry,const Visibility& original,const Visibility& current) {
    expiry=std::min(expiry,original.created+std::chrono::seconds(30));
    if (original.before>current.since)
        expiry=std::min(expiry,current.created+std::chrono::microseconds(original.before-current.since));
}
Result reader_clock(Connection& db) {
    return db.exec(R"SQL(
        SELECT to_char(current_timestamp,'YYYY-MM-DD"T"HH24:MI:SS.US"+08:00"') AS stamp,
            CASE WHEN NOT pg_is_in_recovery() THEN
                pg_postmaster_start_time()::text || '/' || pg_current_snapshot()::text
            END AS visible,
            EXISTS (
                SELECT 1 FROM pg_catalog.pg_class c
                WHERE c.oid=to_regclass('public.jkc_market_release') AND c.relkind='v'
                  AND has_table_privilege(c.oid,'SELECT')
            ) AS releases,
            EXISTS (
                SELECT 1 FROM pg_catalog.pg_index i
                JOIN pg_catalog.pg_class c ON c.oid=i.indexrelid
                JOIN pg_catalog.pg_class d ON d.oid=i.indrelid
                JOIN pg_catalog.pg_am m ON m.oid=c.relam
                JOIN pg_catalog.pg_attribute a ON a.attrelid=i.indrelid AND a.attnum=i.indkey[0]
                WHERE i.indrelid='fund_daily'::regclass AND i.indisvalid AND i.indisready
                    AND i.indpred IS NULL AND a.attname='trade_date' AND m.amname='btree'
                    -- Tiny, newly populated heaps can have no useful planner
                    -- statistics. Keyed probes avoid quadratic joins on them.
                    -- Never infer the size of all partitions from their parent.
                    AND CASE WHEN d.relkind='r' AND d.relpages<1024
                             THEN pg_relation_size(d.oid)>=8388608 ELSE true END
            ) AS indexed_day
    )SQL");
}
bool realtime_phase(const std::string& day,const Visibility& current) {
    return day==current.date && current.since>=34200*second && current.since<54000*second;
}
// Read only accepted public batches in the same transaction as the board.
// Batch identity alone would miss an in-place replacement of a payload.
// Do not retain raw quote or holdings documents in this validation cache.
std::string receipt_set(Connection& db,const Result& clock,const std::string& day,const Visibility& current) {
    if (clock.get(0,"releases")!="t") return {};
    auto rows=db.exec(R"SQL(
        SELECT encode(sha256(convert_to(jsonb_build_array(phase,batch_id,packet_sha256,
                    generated_at,meta,encode(sha256(convert_to(payload::text,'UTF8')),'hex'))::text,
                    'UTF8')),'hex') AS stamp
        FROM public.jkc_market_release
        WHERE day=$1 AND (phase=$2 OR ($3::boolean AND phase='estimate'))
          AND ($4::text='' OR packet_sha256=$4)
        ORDER BY phase,batch_id LIMIT 3
    )SQL",{day,realtime_phase(day,current)?"intraday":"closing",day==current.date?"true":"false",release_pin()});
    if (rows.size()>2) throw Error(503,"行情批次异常");
    std::string result="view";
    for (std::size_t i=0;i<rows.size();++i) result+=rows.get(i,"stamp");
    return result;
}
std::shared_ptr<const Board> load(Pool& pool,const std::shared_ptr<const Board>& previous,Instant& expiry) {
    auto db=pool.acquire();
    const auto started=std::chrono::steady_clock::now();
    Transaction tx(db);
    db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
    db.exec("SET LOCAL jit=off");
    const auto clock=reader_clock(db);
    const auto now=clock.get(0,"stamp");
    const auto day=market_day(db,now.substr(0,10));
    auto revision=visibility(clock,now);
    revision.created=started;
    auto receipts=receipt_set(db,clock,day,revision);
    if (previous && reusable(*previous,revision,day) && previous->releases==receipts) {
        cap_expiry(expiry,previous->visibility,revision);
        tx.commit();
        return previous;
    }
    const bool releases=clock.get(0,"releases")=="t";
    auto quotes=releases?accepted(db,day,now,revision):Quotes{};
    // The recent slice bounds routine reads. Keep the keyed path on older
    // schemas that cannot seek by day. Costs for unexecuted lateral fallbacks
    // can trigger expensive JIT compilation, especially on a cold process.
    const bool indexed=clock.get(0,"indexed_day")=="t";
    // Limit the change to this read-only transaction. The two bitmap probes
    // may prefetch scattered heap pages, without additional SQL workers.
    // Leave disabled prefetch and non-default sizes unchanged.
    if (indexed) db.exec(R"SQL(
        SELECT set_config('effective_io_concurrency','32',true)
        WHERE current_setting('effective_io_concurrency')::integer=1
    )SQL");
    auto rows=db.exec(indexed?sql::board:sql::board_by_code,{day});
    if (rows.empty() || rows.size()>10000) throw Error(503,"行情名单不可用");
    auto snapshot=std::make_shared<Board>();
    snapshot->visibility=std::move(revision);
    snapshot->releases=std::move(receipts);
    bool used=false;
    for (std::size_t i=0;i<rows.size();++i) {
        auto row=rows.json(i,"row");
        normalize(row,quotes,day);
        used=used || !row.at("price_time").is_null();
        auto code=text(row,"code");
        auto encoded=row.dump();
        snapshot->funds.emplace(std::move(code),
            Fund{std::move(row),std::move(encoded),rows.get(i,"lof")=="t",rows.get(i,"etf")=="t"});
    }
    if (releases) overlay_estimates(db,*snapshot,day,now);
    cap_expiry(expiry,snapshot->visibility,snapshot->visibility);
    tx.commit();
    const bool realtime=used && quotes.realtime;
    snapshot->meta={{"generated_at",now},{"data_timestamp",now},{"latest_trading_date",day},
        {"data_type",realtime?"realtime":"closing"},{"realtime_available",realtime},
        {"batch_id",quotes.batch},{"source_time",quotes.source}};
    return snapshot;
}
}

bool Board::current() const noexcept {
    // The monotonic start was sampled before BEGIN. Time in PostgreSQL,
    // encoding or the refresh queue counts against the same hard deadline.
    return std::chrono::steady_clock::now() < visibility.created+
        std::chrono::microseconds(visibility.before-visibility.since);
}
// Validate just before handing a result to the HTTP layer. A changed
// snapshot can include a just-deleted date even during the two-second cache.
// Recheck the active signed cohorts on change, without scanning daily bars.
bool Market::confirm(const Board& board) {
    if (!board.current()) return false;
    auto db=pool_.acquire();
    auto state=db.exec(R"SQL(
        SELECT CASE WHEN NOT pg_is_in_recovery() THEN
                   pg_postmaster_start_time()::text || '/' || pg_current_snapshot()::text
               END AS visible,
               to_char(clock_timestamp(),'YYYY-MM-DD"T"HH24:MI:SS.US"+08:00"') AS stamp
    )SQL");
    const auto& seen=board.visibility;
    const auto now=clock_us(state.get(0,"stamp"),seen.date);
    if (now<seen.since || now>=seen.before) return false;
    auto token=state.maybe(0,"visible");
    if (!seen.token.empty() && token==seen.token) return board.current();
    std::lock_guard guard(board.validation);
    if (!board.current()) return false;
    if (!board.confirmed.empty() && token==board.confirmed) return true;
    Transaction tx(db);
    db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
    db.exec("SET LOCAL jit=off");
    const auto clock=reader_clock(db);
    const auto current=visibility(clock,clock.get(0,"stamp"));
    if (current.date!=seen.date || current.since<seen.since || current.since>=seen.before) return false;
    const auto day=market_day(db,seen.date);
    if (field(board.meta,"latest_trading_date")!=day ||
        receipt_set(db,clock,day,current)!=board.releases) return false;
    tx.commit();
    board.confirmed=current.token;
    return board.current();
}
// A slower validator must not evict a newer, already verified generation.
void Market::discard(const Board& board) {
    std::lock_guard guard(mutex_);
    if (board_.get()==&board) board_.reset();
}
std::shared_ptr<const Board> Market::snapshot() {
    for (int i=0;i<2;++i) {
        auto next=cached();
        if (confirm(*next)) return next;
        discard(*next);
    }
    throw Error(503,"行情时段已切换，请重试");
}
std::shared_ptr<const Board> Market::cached() {
    std::lock_guard guard(mutex_);
    for (int i=0;i<3;++i) {
        const auto now=std::chrono::steady_clock::now();
        if (board_ && now<expires_ && board_->current()) return board_;
        auto expiry=now+std::chrono::seconds(2);
        auto candidate=load(pool_,board_,expiry);
        if (!candidate->current()) {
            board_.reset();
            continue;
        }
        board_=std::move(candidate);
        expires_=expiry;
        return board_;
    }
    throw Error(503,"行情时段已切换，请重试");
}
void Market::invalidate() {
    std::lock_guard guard(mutex_);
    board_.reset();
}
const Fund& Board::find(const std::string& code) const {
    auto it=funds.find(code);
    if (it==funds.end()) throw Error(404,"该基金不在当前名单中");
    return it->second;
}
} // namespace jkc::api
