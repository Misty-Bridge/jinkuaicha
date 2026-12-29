#include "alert_rules.hpp"
#include "jkc/price_evidence.hpp"
#include <set>

namespace jkc::api {
namespace {
using Text=std::optional<std::string>;
struct Input {
    std::string day;
    std::string code;
    Json values;
    Text batch;
    Text time;
    long long available;
};
using Inputs=std::vector<Input>;
constexpr long long second=1000000;
bool trading(long long now) {
    return (now>=34200*second && now<=41400*second) ||
           (now>=46800*second && now<54000*second);
}
Text optional_text(const Json& obj,const char* key) {
    const auto& value=field(obj,key);
    if (!value.is_string() || value.get_ref<const std::string&>().empty()) return std::nullopt;
    return value.get<std::string>();
}

// Missing official NAV or a reverse premium must not invalidate unrelated
// valid price conditions. No null, estimate or reference is coerced to zero.
void comparable(Json& item,const std::string& day) {
    if (field(item,"nav_date")!=day || field(item,"nav_type")!="confirmed" ||
        !positive(field(item,"nav"))) {
        item["nav"]=nullptr;
        item["premium_rate"]=nullptr;
    } else {
        auto expected=premium(field(item,"price"),item.at("nav"));
        if (!finite_number(expected) || field(item,"premium_rate")!=expected)
            item["premium_rate"]=nullptr;
    }
    for (auto key:{"amount","turnover_rate"}) {
        const auto& n=field(item,key);
        if (!finite_number(n) || n<0) item[key]=nullptr;
    }
}
void live_inputs(Inputs& out,const Board& board,const std::string& day,long long now) {
    if (field(board.meta,"latest_trading_date")!=day ||
        field(board.meta,"realtime_available")!=true) return;
    const auto batch=optional_text(board.meta,"batch_id");
    if (!batch || batch->size()>128) return;
    for (const auto& [code,fund]:board.funds) {
        const auto& row=fund.data;
        const auto stamp=optional_text(row,"price_time");
        if (!stamp || field(row,"price_date")!=day || field(row,"batch_id")!=*batch ||
            field(row,"price_basis")!="quote" || field(row,"is_suspended")==true ||
            !positive(field(row,"volume")) || !positive(field(row,"realtime_price")) ||
            field(row,"price")!=field(row,"realtime_price")) continue;
        if (!trade::priced(trade::inspect(row,true))) continue;
        auto time=clock_us(*stamp,day);
        if (time<33900*second || time>now || now-time>360*second ||
            (now>=46800*second && time<46800*second)) continue;
        auto item=row;
        item["close"]=nullptr; // The current trade is not the official close.
        comparable(item,day);
        out.push_back({day,code,std::move(item),batch,stamp,time});
    }
}
void settled_inputs(Inputs& out,Pool& pool,const std::string& today,bool prior) {
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
    (void)market_day(db,today);
    auto result=db.exec(R"SQL(
        SELECT to_jsonb(v) AS item FROM (
            SELECT d.code,d.trade_date,d.open,d.high,d.low,d.close,d.volume,d.amount,d.turnover_rate,d.change_pct,
                d.nav,d.nav_date,d.nav_type,d.premium_rate,d.data_source,d.fetch_batch_id
            FROM fund_daily d JOIN fund_info f USING(code) JOIN trade_calendar c USING(trade_date)
            WHERE d.trade_date=$1::date-$2::integer AND c.is_trading AND btrim(f.name)<>''
              AND d.close>0 AND d.volume>0 AND d.suspension_status IS DISTINCT FROM 'suspended'
              AND EXISTS(SELECT 1 FROM fund_category k WHERE k.code=d.code AND k.category IN ('LOF','ETF'))
            ORDER BY d.code LIMIT 10001
        ) v
    )SQL",{today,prior?"1":"0"});
    tx.commit();
    if (result.size()>10000) throw Error(503,"预警行情超出受控范围");
    for (std::size_t i=0;i<result.size();++i) {
        auto row=result.json(i,"item");
        auto code=row.at("code").get<std::string>();
        if (!fund_code(code) || !stored_price(row) || !positive(field(row,"volume"))) continue;
        auto day=row.at("trade_date").get<std::string>();
        auto batch=optional_text(row,"fetch_batch_id");
        if (trade::inspect(row)==trade::Evidence::rounded) row["amount"]=nullptr;
        row["price"]=row.at("close");
        comparable(row,day);
        // A day bar has no intraday timestamp. Do not invent one for the event.
        out.push_back({day,code,std::move(row),batch,std::nullopt,54000*second});
    }
}

std::set<std::string> active_owners(Pool& identity,const Result& page) {
    Json owners=Json::array();
    for (std::size_t i=0;i<page.size();++i) owners.push_back(page.get(i,"user_id"));
    auto db=identity.acquire();
    if (!db.exec("SELECT FROM jkc_identity.import_state WHERE NOT sealed LIMIT 1").empty())
        throw Error(503,"身份同步中，预警评估暂停");
    auto accounts=db.exec(R"SQL(
        SELECT a.id FROM jkc_identity.accounts a WHERE state='active'
          AND NOT EXISTS(SELECT 1 FROM jkc_identity.import_state WHERE NOT sealed)
          AND a.id IN (SELECT value::uuid FROM jsonb_array_elements_text($1::jsonb))
          AND NOT EXISTS(SELECT 1 FROM jkc_identity.account_closures x WHERE x.account_id=a.id)
    )SQL",{owners.dump()});
    std::set<std::string> enabled;
    for (std::size_t i=0;i<accounts.size();++i) enabled.insert(accounts.get(i,"id"));
    return enabled;
}

bool record(Connection& db,const Result& rules,std::size_t index,const Input& hit) {
    auto result=db.exec(R"SQL(
        WITH recorded AS (
            INSERT INTO jkc_modules.alert_event
                    (rule_id,user_id,version,batch_id,code,price_date,source_kind,source_time)
            SELECT id,user_id,version,$4,$5,$6::date,$7,$8::timestamptz
            FROM jkc_modules.alert WHERE id=$1 AND user_id=$2 AND version=$3 AND is_active
                AND (last_trade_date IS NULL OR last_trade_date<$6)
            ON CONFLICT(rule_id,price_date) DO NOTHING RETURNING rule_id,price_date,created_at
        )
        UPDATE jkc_modules.alert a SET last_triggered_at=r.created_at,last_trade_date=r.price_date
        FROM recorded r WHERE a.id=r.rule_id
    )SQL",{rules.get(index,"id"),rules.get(index,"user_id"),rules.get(index,"version"),
           hit.batch,hit.code,hit.day,hit.time?"intraday":"closing",hit.time});
    return result.affected()==1;
}

const Input* match(const Result& rules,std::size_t i,const Inputs& candidates) {
    const auto code=rules.maybe(i,"fund_code");
    const auto last=rules.maybe(i,"last_trade_date");
    const auto activation=rules.get(i,"activation");
    const auto start_day=activation.substr(0,10);
    const auto start=clock_us(activation,start_day);
    if (start<0) return nullptr;
    const AlertCondition condition(rules.json(i,"condition"));
    for (const auto& candidate:candidates) {
        if ((code && *code!=candidate.code) || (last && *last>=candidate.day) ||
            start_day>candidate.day || (start_day==candidate.day && start>candidate.available))
            continue;
        if (condition.matches(candidate.values)) return &candidate;
    }
    return nullptr;
}
} // namespace

void evaluate_at(const Features& f,const std::string& stamp,const Board* live) {
    const auto today=stamp.substr(0,10);
    auto now=clock_us(stamp,today);
    if (now<0) throw std::invalid_argument("invalid clock");
    Inputs candidates;
    if (live && trading(now)) live_inputs(candidates,*live,today,now);
    if (now>=54000*second) settled_inputs(candidates,f->market->pool(),today,false);
    if (now>=30600*second && now<43200*second)
        settled_inputs(candidates,f->market->pool(),today,true);
    if (candidates.empty()) return;
    auto db=f->store.acquire();
    auto upper=db.exec("SELECT max(id) AS ceiling FROM jkc_modules.alert WHERE is_active").maybe(0,"ceiling");
    if (!upper) return;
    std::string cursor="0";
    while (!stopping()) {
        Transaction tx(db);
        auto page=db.exec(R"SQL(
            SELECT id,user_id,version,condition,fund_code,last_trade_date,
                to_char(updated_at,'YYYY-MM-DD"T"HH24:MI:SS.US"+08:00"') AS activation
            FROM jkc_modules.alert
            WHERE is_active AND id>$1 AND id<=$2 AND (last_trade_date IS NULL OR last_trade_date<$3)
            ORDER BY id LIMIT 50 FOR UPDATE SKIP LOCKED
        )SQL",{cursor,upper,today});
        if (page.empty()) {tx.commit();break;}
        const auto owners=active_owners(f->identity,page);
        std::size_t recorded=0;
        for (std::size_t i=0;i<page.size();++i) {
            if (!owners.count(page.get(i,"user_id"))) continue;
            try {
                if (const auto* hit=match(page,i,candidates)) recorded+=record(db,page,i,*hit);
            } catch (const Error& e) {
                if (e.status!=422) throw;
                ++f->detector->invalid;
            }
        }
        cursor=page.get(page.size()-1,"id");
        if (live && !live->current()) return;
        tx.commit();
        f->detector->recorded+=recorded;
        if (page.size()<50 || cursor==upper) break;
    }
}

void evaluate_alerts(const Features& f) {
    auto stamp=[&] {
        auto db=f->store.acquire();
        auto result=db.exec(R"SQL(
            SELECT to_char(current_timestamp,'YYYY-MM-DD"T"HH24:MI:SS.US"+08:00"') AS stamp
            WHERE EXISTS(SELECT 1 FROM jkc_modules.alert WHERE is_active AND
               (last_trade_date IS NULL OR last_trade_date<current_date))
        )SQL");
        return result.empty()?std::string{}:result.get(0,"stamp");
    }();
    if (stamp.empty()) return;
    const auto now=clock_us(stamp,stamp.substr(0,10));
    auto board=trading(now)?f->market->snapshot():nullptr;
    evaluate_at(f,stamp,board.get());
}
} // namespace jkc::api
