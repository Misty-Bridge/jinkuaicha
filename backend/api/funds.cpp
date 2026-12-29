#include "market.hpp"
#include <algorithm>
#include <array>
#include <set>

namespace jkc::api {
namespace {
using Selection=std::set<std::string>;
bool flag(const Request& req,const char* key) {
    const auto value=query(req,key,"false");
    if (value!="true" && value!="false") throw Error(422,"筛选开关无效");
    return value=="true";
}

void list(const PublicMarket& market,Pool* identity,const Request& req,Response& res,bool ranking,
          const Selection* subset=nullptr) {
    const auto page=ranking?1:integer(req,"page",1,1,1000000);
    const auto size=ranking?50:integer(req,"size",50,1,subset?100:3000);
    auto sort=ranking?std::string("premium_rate"):query(req,"sort","amount");
    const auto order=ranking?std::string("desc"):query(req,"order","desc");
    static const std::set<std::string> keys={"premium_rate","close","price","amount","volume",
        "turnover_rate","change_pct","nav","float_share","aum","code","name","avg_premium_3d"};
    if (!keys.contains(sort)) sort="amount";
    if (sort=="close") sort="price";
    const auto search=query(req,"search",{},128);
    const auto type=query(req,"fund_type");
    const auto mode=query(req,"filter_mode");
    Selection favorites;
    if (mode=="watchlist") {
        auto user=require_principal(req,identity);
        auto db=identity->acquire();
        auto codes=db.exec("SELECT fund_code FROM jkc_identity.watchlist WHERE account_id=$1",{user.id});
        for (std::size_t i=0;i<codes.size();++i) favorites.insert(codes.get(i,"fund_code"));
        subset=&favorites;
    }
    const bool screen=subset || req.has_param("show_missing_premium") || req.has_param("show_suspended") ||
        req.has_param("show_unpurchasable") || query(req,"profile")=="filtered";
    const bool show_missing=!screen || flag(req,"show_missing_premium");
    const bool show_suspended=!screen || flag(req,"show_suspended");
    const bool show_unpurchasable=!screen || flag(req,"show_unpurchasable");
    struct Range {
        const char* key;
        std::optional<double> low,high;
    };
    const std::array<Range,3> ranges={{
        {"premium_rate",number(req,"premium_min"),number(req,"premium_max")},
        {"amount",number(req,"amount_min"),number(req,"amount_max")},
        {"turnover_rate",number(req,"turnover_min"),{}}
    }};
    market->respond([&](const std::shared_ptr<const Board>& board) {
        std::vector<const Fund*> result;
        result.reserve(board->funds.size());
        int positive_count=0,negative_count=0,flat=0;
        double sum=0;
        for (const auto& [code,fund]:board->funds) {
            if ((mode=="etf" && !fund.etf) || (mode=="lof" && !fund.lof)) continue;
            if (subset && !subset->contains(code)) continue;
            const auto& row=fund.data;
            if ((!show_missing && row.at("premium_rate").is_null()) ||
                (!show_suspended && row.at("is_suspended")==true) ||
                (!show_unpurchasable && row.at("can_purchase")==false)) continue;
            if (!search.empty() && code.find(search)==std::string::npos &&
                row.at("name").get_ref<const std::string&>().find(search)==std::string::npos) continue;
            if (!type.empty() && row.at("fund_type")!=type) continue;
            const auto& rate=row.at("premium_rate");
            if (ranking && (rate.is_null() || row.at("is_suspended")==true || row.at("can_purchase")==false)) continue;
            const bool skip=std::any_of(ranges.begin(),ranges.end(),[&](const Range& r){
                const auto& v=row.at(r.key);
                return (r.low && (!finite_number(v) || v<*r.low)) ||
                       (r.high && (!finite_number(v) || v>*r.high));
            });
            if (skip) continue;
            if (finite_number(rate)) {
                sum+=rate.get<double>();
                if (rate>0) ++positive_count;
                else if (rate<0) ++negative_count;
                else ++flat;
            }
            result.push_back(&fund);
        }
        // Codes are ascending before stable_sort. Ties and unknown values are deterministic.
        std::stable_sort(result.begin(),result.end(),[&](const Fund* a,const Fund* b) {
            const auto& x=a->data.at(sort);
            const auto& y=b->data.at(sort);
            if (x.is_null() || y.is_null()) return !x.is_null() && y.is_null();
            return order=="asc"?x<y:x>y;
        });
        Json meta=board->meta;
        meta.update({{"page",page},{"size",size},{"total",result.size()},
            {"total_pages",(result.size()+size-1)/size},
            {"summary",{{"premium_count",positive_count},{"discount_count",negative_count},{"flat_count",flat}}}});
        const auto count=positive_count+negative_count+flat;
        meta["kpi"]=meta["summary"];
        meta["kpi"]["avg_premium_rate"]=count?rounded(sum/count):Json(nullptr);
        const auto first=static_cast<std::size_t>(page-1)*size;
        const auto last=std::min(result.size(),first+size);
        std::string body;
        if (first<last) body.reserve((last-first)*1500);
        body=R"({"code":0,"message":"ok","data":[)";
        for (auto i=first;i<last;++i) {
            if (i!=first) body.push_back(',');
            if (mode=="etf" && result[i]->lof) {
                auto row=result[i]->data;
                row["category"]="ETF";
                body+=row.dump();
            } else body+=result[i]->encoded;
        }
        body+=R"(],"meta":)";
        body+=meta.dump();
        body.push_back('}');
        res.set_content(std::move(body),"application/json; charset=utf-8");
    });
}
}

void register_funds(Server& server,const PublicMarket& market,Pool* identity) {
    register_details(server,market);
    server.Get("/api/v1/funds",[market,identity](const Request& req,Response& res){
        list(market,identity,req,res,false);
    });
    server.Post("/api/v1/funds/query",[market,identity](const Request& req,Response& res) {
        if (req.target.find('?')!=std::string::npos) throw Error(422,"自选参数只允许放在请求体");
        const auto body=read_object(req,128*1024);
        const auto& codes=field(body,"codes");
        if (!codes.is_array() || codes.empty() || codes.size()>5000) throw Error(422,"自选数量不符");
        Selection subset;
        for (const auto& code:codes) {
            if (!code.is_string() || !fund_code(code.get_ref<const std::string&>())) throw Error(422,"代码无效");
            subset.insert(code.get<std::string>());
        }
        Request params;
        const std::set<std::string> numeric={"page","size","premium_min","premium_max","amount_min","amount_max","turnover_min"};
        const std::set<std::string> flags={"show_missing_premium","show_suspended","show_unpurchasable"};
        const std::set<std::string> strings={"sort","order","search","fund_type"};
        for (const auto& [k,v]:body.items()) {
            if (k=="codes") continue;
            if (numeric.contains(k) && finite_number(v)) params.params.emplace(k,v.dump());
            else if (flags.contains(k) && v.is_boolean()) params.params.emplace(k,v.dump());
            else if (strings.contains(k) && v.is_string()) params.params.emplace(k,v.get<std::string>());
            else throw Error(422,"筛选字段无效");
        }
        if (!params.has_param("sort")) params.params.emplace("sort","premium_rate");
        list(market,identity,params,res,false,&subset);
    });
    server.Get("/api/v1/funds/rankings",[market,identity](const Request& req,Response& res){
        list(market,identity,req,res,true);
    });
    server.Get("/api/v1/funds/batch",[market](const Request& req,Response& res) {
        const auto codes=parse_codes(query(req,"codes",{},1024));
        market->respond([&](const std::shared_ptr<const Board>& board) {
            Json rows=Json::array();
            for (const auto& code:codes) {
                auto found=board->funds.find(code);
                if (found!=board->funds.end()) rows.push_back(found->second.data);
            }
            auto meta=board->meta;
            meta["total"]=rows.size();
            ok(res,rows,meta);
        });
    });
    server.Get(R"(/api/v1/funds/([0-9]{6}))",[market](const Request& req,Response& res){
        market->respond([&](const std::shared_ptr<const Board>& board) {
            const auto code=req.matches[1].str();
            auto data=board->find(code).data;
            auto db=market->pool().acquire();
            auto extra=db.exec("SELECT holdings,quarter FROM fund_holdings WHERE code=$1 AND report_date<=current_date",{code});
            if (!extra.empty()) {
                const auto items=extra.json(0,"holdings");
                if (!items.is_array() || items.size()>2000) throw Error(503,"持仓数据不完整");
                data["holdings"]=Json::array();
                for (const auto& entry:items) {
                    const auto& key=field(entry,"code");
                    if (!key.is_string() || key.get_ref<const std::string&>().size()>12) continue;
                    Json item={{"code",key},{"name",field(entry,"name").is_string()?field(entry,"name"):Json(nullptr)}};
                    for (auto name:{"weight","pct","ratio","shares","market_value"})
                        if (finite_number(field(entry,name))) item[name]=entry.at(name);
                    data.at("holdings").push_back(std::move(item));
                }
                if (auto quarter=extra.maybe(0,"quarter")) data["holding_quarter"]=*quarter;
            }
            auto meta=board->meta;
            meta["total"]=1;
            data["meta"]=meta;
            ok(res,data,meta);
        });
    });
}
} // namespace jkc::api
