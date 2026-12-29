#include "market.hpp"
#include "jkc/price_evidence.hpp"
#include "jkc/dated_trade.hpp"
#include <algorithm>
#include <cmath>
#include <deque>
#include <set>

namespace jkc::api {
namespace {
Json holding_reason(const std::string& name) {
    if (name.find("货币")!=std::string::npos) return "货币基金不展示股票持仓";
    if (name.find("债")!=std::string::npos && name.find("QDII")==std::string::npos)
        return "债券基金以债券资产为主，暂无股票持仓";
    if (name.find("FOF")!=std::string::npos || name.find("基金中基金")!=std::string::npos)
        return "FOF 基金主要持有其他基金份额";
    for (auto term:{"原油","黄金","白银","贵金属","大宗商品","油气"})
        if (name.find(term)!=std::string::npos) return "商品基金暂无可展示的股票持仓";
    return "暂无已披露持仓";
}

bool meaningful(const Json& e) {
    const auto& base=field(e,"base_nav");
    const auto& est=field(e,"est_nav");
    const auto& change=field(e,"est_change_pct");
    return positive(base) && positive(est) &&
           ((finite_number(change) && std::abs(change.get<double>())>=1e-9) ||
            std::abs(est.get<double>()-base.get<double>())>1e-9);
}
Json average(const std::deque<Json>& window) {
    int n=0;
    double sum=0;
    for (const auto& rate:window) if (finite_number(rate)) {
        ++n;
        sum+=rate.get<double>();
    }
    return n?rounded(sum/n):Json(nullptr);
}
}

Json holdings(Pool& pool,const std::string& code) {
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
    auto data=db.exec(R"SQL(
        SELECT i.name,h.quarter,h.report_date,h.holdings,to_jsonb(h.updated_at) AS updated
        FROM fund_info i LEFT JOIN fund_holdings h ON h.code=i.code AND h.report_date<=current_date
        WHERE i.code=$1
    )SQL",{code});
    if (data.empty()) throw Error(404,"暂无基金资料");
    Json result={{"code",code},{"name",data.get(0,"name")},{"quarter",nullptr},{"report_date",nullptr},
                 {"holdings",Json::array()},{"no_holdings_reason",nullptr}};
    if (auto q=data.maybe(0,"quarter")) result["quarter"]=*q;
    if (auto d=data.maybe(0,"report_date")) result["report_date"]=*d;
    result["updated_at"]=data.json(0,"updated");
    auto portfolio=data.json(0,"holdings");
    if (portfolio.is_null() || portfolio.empty()) {
        result["no_holdings_reason"]=holding_reason(data.get(0,"name"));
        tx.commit();
        return result;
    }
    if (!portfolio.is_array() || portfolio.size()>2000) throw Error(503,"持仓数据不完整");
    auto prices=db.exec(R"SQL(
        WITH keys AS (
            SELECT DISTINCT value->>'code' AS code FROM jsonb_array_elements($1::jsonb)
        )
        SELECT k.code,m.name,d.change_pct,d.trade_date
        FROM keys k LEFT JOIN asset_master m USING(code) LEFT JOIN asset_daily d
          ON d.code=k.code AND d.trade_date=(
             SELECT max(trade_date) FROM trade_calendar WHERE is_trading AND
             trade_date<=current_date-CASE WHEN localtime<time '09:30' THEN 1 ELSE 0 END)
        WHERE k.code IS NOT NULL
    )SQL",{portfolio.dump()});
    std::map<std::string,std::size_t> lookup;
    for (std::size_t i=0;i<prices.size();++i) lookup.emplace(prices.get(i,"code"),i);
    for (const auto& entry:portfolio) {
        const auto& key=field(entry,"code");
        if (!key.is_string() || key.get_ref<const std::string&>().size()>12) continue;
        Json row={{"code",key},{"name",field(entry,"name")},{"weight",field(entry,"weight")},
                  {"change_pct",nullptr},{"trade_date",nullptr}};
        for (auto value:{"pct","ratio"}) if (finite_number(field(entry,value))) row[value]=entry.at(value);
        if (!finite_number(row["weight"])) row["weight"]=nullptr;
        if (auto at=lookup.find(key.get_ref<const std::string&>());at!=lookup.end()) {
            const auto i=at->second;
            if (auto title=prices.maybe(i,"name"); title && (!row["name"].is_string() || row["name"]==""))
                row["name"]=*title;
            if (auto date=prices.maybe(i,"trade_date")) {
                row["trade_date"]=*date;
                if (auto raw=prices.maybe(i,"change_pct")) {
                    auto pct=std::stod(*raw);
                    if (std::isfinite(pct)) row["change_pct"]=pct;
                }
            }
        }
        if (!row["name"].is_string()) row["name"]="";
        result["holdings"].push_back(std::move(row));
    }
    if (result.at("holdings").empty()) throw Error(503,"持仓缺失标的代码");
    tx.commit();
    return result;
}

Json chart(Pool& pool,const std::string& code,int days) {
    auto db=pool.acquire();
    auto rows=db.exec(R"SQL(
        WITH series AS NOT MATERIALIZED (
            SELECT trade_date,open,high,low,close,data_source,nav,nav_date,nav_type,volume,amount,change_pct,
                   float_share,turnover_rate,suspension_status FROM fund_daily WHERE code=$1
        ), window_days AS MATERIALIZED (
            SELECT * FROM series WHERE trade_date<=current_date
            ORDER BY trade_date DESC LIMIT $2
        ), before_window AS (
            SELECT * FROM series d
            WHERE trade_date<(SELECT min(trade_date) FROM window_days)
              AND )SQL"+trade::dated_trade_sql+R"SQL(
            ORDER BY trade_date DESC LIMIT 2
        ), daily AS (
            SELECT *,true AS show FROM window_days UNION ALL SELECT *,false AS show FROM before_window
        )
        SELECT d.show,to_jsonb(r) AS point,to_jsonb(e) AS estimate
        FROM daily d
        CROSS JOIN LATERAL (
            SELECT d.trade_date AS date,d.open,d.high,d.low,d.close,d.data_source AS price_source,d.nav,d.nav_date,d.nav_type,
                d.volume,d.amount,d.change_pct,d.float_share,d.turnover_rate,d.suspension_status,
                CASE WHEN lower(btrim(coalesce(d.data_source,'')))='fallback' THEN 'fallback'
                    WHEN lower(btrim(d.data_source)) ~ '(qfq|hfq|前复权|后复权|^复权$|(^|[^a-z])adjusted([^a-z]|$))'
                    THEN 'adjusted' ELSE 'stored' END AS price_basis
        ) r
        LEFT JOIN LATERAL (
            SELECT est_nav,est_change_pct,nav AS base_nav,snapshot_time FROM fund_est_nav a
            WHERE a.code=$1 AND a.trade_date=d.trade_date AND a.snapshot_time::date=d.trade_date
              AND a.snapshot_time::time BETWEEN time '15:00' AND time '15:10'
              AND a.snapshot_time<=current_timestamp AND a.est_nav>0 AND a.est_nav<'Infinity'::numeric
              AND a.nav=(SELECT nav FROM fund_est_nav f WHERE f.code=$1 AND f.trade_date=a.trade_date
                         AND f.snapshot_time::date=f.trade_date ORDER BY f.snapshot_time LIMIT 1)
            ORDER BY a.snapshot_time DESC LIMIT 1
        ) e ON d.show
        ORDER BY d.trade_date
    )SQL",{code,std::to_string(days)});
    Json points=Json::array();
    std::deque<Json> window;
    for (std::size_t i=0;i<rows.size();++i) {
        auto r=rows.json(i,"point");
        const auto est=rows.json(i,"estimate");
        const bool traded=stored_price(r);
        const auto evidence=trade::inspect(r);
        if (evidence==trade::Evidence::rounded) r["amount"]=nullptr;
        if (evidence==trade::Evidence::conflict)
            for (auto k:{"volume","amount","turnover_rate","change_pct"}) r[k]=nullptr;
        for (auto k:{"open","high","low"}) r.erase(k);
        if (r.at("nav_type")!="confirmed" || !positive(r["nav"]) ||
            !r["nav_date"].is_string() || r["nav_date"]>r["date"]) {
            r["nav"]=nullptr;
            r["nav_date"]=nullptr;
        }
        r["price"]=traded?r["close"]:Json(nullptr);
        r["price_date"]=traded?r["date"]:Json(nullptr);
        r["premium_rate"]=premium(r["price"],r["nav"]);
        if (traded) {
            if (window.size()==3) window.pop_front();
            window.push_back(r.at("premium_rate"));
        }
        if (rows.get(i,"show")!="t") continue;
        r["avg_premium_3d"]=average(window);
        for (auto key:{"amount","volume","change_pct","turnover_rate","float_share"})
            if (r["price_basis"]!="stored" || !finite_number(r[key]) ||
                (std::string_view(key)!="change_pct" && r[key]<0)) r[key]=nullptr;
        r["on_exchange_shares"]=r["float_share"];
        if (!positive(r["float_share"]) && positive(r["volume"]) && positive(r["turnover_rate"]))
            r["on_exchange_shares"]=rounded(r["volume"].get<double>()/r["turnover_rate"].get<double>(),2);
        const bool usable=meaningful(est);
        r["est_nav"]=usable?est.at("est_nav"):Json(nullptr);
        r["est_nav_time"]=usable?est.at("snapshot_time"):Json(nullptr);
        r["est_nav_realized"]=r["nav_date"]==r["date"]?r["nav"]:Json(nullptr);
        r["est_nav_error"]=premium(r["est_nav"],r["est_nav_realized"]);
        r.erase("close");
        points.push_back(std::move(r));
    }
    return points;
}

Json estimate(Pool& pool,const Json& fund) {
    if (fund.at("is_stale")!=false || fund.at("nav_lagged")!=true ||
        field(fund,"latest_nav_date")==fund.at("price_date")) return nullptr;
    auto db=pool.acquire();
    if (field(fund,"est_batch_id").is_string()) {
        auto accepted=db.exec(R"SQL(
            SELECT data->$1::text AS item FROM jkc_ingest_estimate
            WHERE day=$2 AND batch_id=$3 AND data ? $1::text
              AND generated_at<=current_timestamp AND meta->'all_confirmed'='false'::jsonb
              AND meta->>'batch_id'=batch_id AND meta->>'source_version'='holdings-qt-v1'
              AND meta->>'unit'='CNY/percent' AND meta->>'trade_date'=day::text
        )SQL",{fund.at("code").get<std::string>(),fund.at("price_date").get<std::string>(),
               fund.at("est_batch_id").get<std::string>()});
        if (accepted.empty()) throw Error(503,"估算批次已更新，请重新读取");
        auto item=accepted.json(0,"item");
        if (field(item,"generated_at")!=fund.at("est_generated_at") || field(item,"nav")!=fund.at("nav") ||
            field(item,"est_nav")!=fund.at("est_nav")) throw Error(503,"估算批次无法核实");
        Json result={{"code",fund.at("code")},{"trade_date",fund.at("price_date")},
                     {"est_premium_rate",fund.at("est_premium_rate")},{"est_nav_time",fund.at("est_generated_at")}};
        for (auto key:{"nav","nav_date","est_nav","est_change_pct","generated_at","holdings_contrib",
                       "index_contrib","coverage","holding_details","index_detail","report_date",
                       "earliest_source_at","latest_source_at","holding_coverage","quoted_holdings","quality"})
            result[key]=field(item,key);
        return result;
    }
    // A current cohort supersedes legacy slices, even when an item is absent,
    // stale, rejected, or every NAV has since been officially disclosed.
    if (db.exec("SELECT to_regclass('jkc_ingest_estimate') IS NOT NULL AS present").get(0,"present")=="t" &&
        !db.exec("SELECT 1 FROM jkc_ingest_estimate WHERE day=$1",
                 {fund.at("price_date").get<std::string>()}).empty()) return nullptr;
    auto rows=db.exec(R"SQL(
        SELECT to_jsonb(t) AS point FROM (
            SELECT code,trade_date,est_nav,est_change_pct,holdings_contrib,index_contrib,coverage,
                   nav AS base_nav,snapshot_time
            FROM fund_est_nav e
            WHERE code=$1 AND trade_date=$2 AND nav=$3 AND snapshot_time::date=trade_date
             AND snapshot_time<=current_timestamp AND est_nav>0 AND est_nav<'Infinity'::numeric
             AND ((snapshot_time::time BETWEEN time '15:00' AND time '15:10')
                  OR (trade_date=current_date AND localtime<time '15:00'
                      AND (snapshot_time::time BETWEEN time '09:25' AND time '11:30'
                          OR snapshot_time::time>=time '13:00')
                      AND snapshot_time>=(CASE WHEN localtime>=time '11:30' AND localtime<time '13:00'
                          THEN current_date+time '11:30' ELSE current_timestamp END)-interval '6 minutes'))
            ORDER BY snapshot_time DESC LIMIT 1
        ) t
    )SQL",{fund.at("code").get<std::string>(),fund.at("price_date").get<std::string>(),fund.at("nav").dump()});
    if (rows.empty()) return nullptr;
    auto e=rows.json(0,"point");
    if (!meaningful(e)) return nullptr;
    e["nav"]=e.at("base_nav");
    e["nav_date"]=fund.at("nav_date");
    e["est_nav_time"]=e.at("snapshot_time");
    e["est_premium_rate"]=premium(fund.at("price"),e.at("est_nav"));
    e["holding_details"]=Json::array();
    e["source"]="fund_est_nav";
    return e;
}

Json profit(const Request& req,const Json& f) {
    const auto max_cap=number(req,"max_capital").value_or(1000.);
    const auto commission=number(req,"commission_rate").value_or(1.5);
    const auto minimum=number(req,"commission_min").value_or(5.);
    if (max_cap<=0 || max_cap>1e15 || commission<0 || commission>10000 || minimum<0 || minimum>1e15)
        throw Error(422,"本金或佣金参数无效");
    auto denied=[&](const std::string& why,const Json& limit=Json(nullptr)) -> Json {
        return {{"rate",0},{"amount",0},{"capital",0},
            {"direction",why=="暂停申购" || why=="暂停赎回"?why:"不建议交易"},{"reason",why},
            {"breakdown",{{"max_capital",max_cap},{"purchase_limit",limit}}}};
    };
    const auto rate=premium(f.at("price"),f.at("nav"));
    if (f.at("is_stale")!=false || rate.is_null()) return denied("行情过期或数据不足");
    if (f.at("is_suspended")!=false || f.at("status_unknown")!=false)
        return denied("停牌或交易状态未知");
    if (rate==0) return denied("平价");
    const bool buy=rate>0;
    const auto& fee=f.at(buy?"purchase_fee_rate":"redemption_fee_rate");
    const auto& limit=f.at("purchase_limit");
    auto cap=max_cap;
    if (buy) {
        if (f.at("can_purchase")==false || limit==0) return denied("暂停申购",0);
        if (f.at("can_purchase")!=true || (!limit.is_null() && !positive(limit)))
            return denied("申购状态或限额未知");
        if (positive(limit)) cap=std::min(cap,limit.get<double>());
    } else if (f.at("can_redeem")!=true) {
        return denied(f.at("can_redeem")==false?"暂停赎回":"赎回状态未知");
    }
    if (!finite_number(fee) || fee<0 || fee>100) return denied("费率未知");
    const auto cost=fee.get<double>();
    const auto raw=cap*commission/10000;
    const auto effective=std::max(raw,minimum);
    const auto effective_rate=100*effective/cap;
    const auto delta=std::abs(rate.get<double>());
    const auto net=delta-cost-effective_rate;
    if (net<=0 || !std::isfinite(net))
        return denied(buy?"交易成本高于溢价收益":"交易成本高于折价收益",limit);
    Json breakdown={{"commission_rate_pct",rounded(commission,2)},
        {"actual_commission",rounded(effective,2)},{"raw_commission",rounded(raw,2)},
        {"is_min_commission",raw<minimum},{"purchase_limit",limit},{"max_capital",max_cap}};
    breakdown[buy?"premium_rate":"discount_rate"]=delta;
    breakdown[buy?"purchase_fee_rate":"redemption_fee_rate"]=fee;
    breakdown[buy?"purchase_fee_amount":"redemption_fee_amount"]=rounded(cap*cost/100,2);
    breakdown[buy?"sell_commission_rate":"buy_commission_rate"]=rounded(effective_rate);
    breakdown[buy?"sell_commission_amount":"buy_commission_amount"]=rounded(effective,2);
    return {{"rate",rounded(net)},{"amount",rounded(cap*net/100,2)},{"capital",cap},
            {"direction",buy?"溢价套利":"折价套利"},{"breakdown",breakdown}};
}

void register_details(Server& server,const PublicMarket& market) {
    server.Get(R"(/api/v1/funds/([0-9]{6})/(holdings|profit|est_nav|chart))",
        [market](const Request& req,Response& res){
            const auto code=req.matches[1].str();
            const auto action=req.matches[2].str();
            const auto board=market->snapshot();
            const auto& fund=board->find(code).data;
            if (action=="chart") ok(res,chart(market->pool(),code,integer(req,"days",30,1,365)));
            else if (action=="holdings") ok(res,holdings(market->pool(),code));
            else if (action=="profit") ok(res,profit(req,fund));
            else {
                auto point=estimate(market->pool(),fund);
                if (point.is_null()) {
                    const auto reason=fund.at("price_date")==fund.at("latest_nav_date") &&
                        !fund.at("price_date").is_null()?"当日净值已披露":"暂缺同日有效估算";
                    send_json(res,{{"code",0},{"data",nullptr},{"message",reason}});
                } else ok(res,point);
            }
        });
}
} // namespace jkc::api
