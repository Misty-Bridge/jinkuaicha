#include "service.hpp"
#include "jkc/dated_trade.hpp"
#if !JKC_IDENTITY_ONLY
#include "market.hpp"
#endif
#if JKC_MODULES_ENABLED
#include "modules.hpp"
#endif
#if JKC_IDENTITY_ENABLED
#include "../identity/internal.hpp"
#endif
#include "jkc/origin.hpp"
#include <cstdlib>
#include <atomic>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cctype>
#include <set>

namespace jkc::api {
namespace { std::atomic<bool> shutting_down{false}; }
bool stopping() noexcept { return shutting_down.load(); }
void stop_background() noexcept { shutting_down.store(true); }
void ok(Response& res,const Json& data,const Json& meta) {
    Json body={{"code",0},{"message","ok"},{"data",data}};
    if (!meta.is_null()) body["meta"]=meta;
    send_json(res,body);
}
std::string query(const Request& req,const char* key,std::string fallback,std::size_t limit) {
    const auto count=req.get_param_value_count(key);
    if (!count) return fallback;
    const auto value=req.get_param_value(key);
    if (count!=1 || value.size()>limit || value.find('\0')!=std::string::npos)
        throw Error(422,"参数无效或重复");
    return value;
}
int integer(const Request& req,const char* key,int fallback,int lo,int hi) {
    if (!req.has_param(key)) return fallback;
    const auto value=query(req,key);
    int n=0;
    auto [end,error]=std::from_chars(value.data(),value.data()+value.size(),n);
    if (error!=std::errc{} || end!=value.data()+value.size() || n<lo || n>hi)
        throw Error(422,"整数参数超出范围");
    return n;
}
std::optional<double> number(const Request& req,const char* key) {
    if (!req.has_param(key)) return std::nullopt;
    const auto value=query(req,key);
    double n=0;
    auto [end,error]=std::from_chars(value.data(),value.data()+value.size(),n);
    if (error!=std::errc{} || end!=value.data()+value.size() || !std::isfinite(n))
        throw Error(422,"数值参数无效");
    return n;
}
Json read_object(const Request& req,std::size_t maximum) {
    const auto type=req.get_header_value("Content-Type");
    if (req.get_header_value_count("Content-Type")!=1 ||
        (type!="application/json" && !type.starts_with("application/json;")))
        throw Error(415,"需要 JSON 请求");
    if (req.body.size()>maximum) throw Error(413,"请求过大");
    Json result;
    std::vector<std::set<std::string>> names;
    try {
        result=Json::parse(req.body,[&](int depth,Json::parse_event_t event,Json& item) {
            if (depth>12) throw Error(422,"JSON 嵌套过深");
            if (event==Json::parse_event_t::object_start) names.emplace_back();
            else if (event==Json::parse_event_t::object_end) names.pop_back();
            else if (event==Json::parse_event_t::key &&
                     !names.back().insert(item.get<std::string>()).second) throw Error(422,"字段重复");
            else if (event==Json::parse_event_t::value && item.is_string() &&
                     item.get_ref<const std::string&>().find(char(0))!=std::string::npos)
                throw Error(422,"字段无效");
            return true;
        });
    } catch (const Json::exception&) { throw Error(422,"JSON 解析失败"); }
    if (!result.is_object()) throw Error(422,"需要 JSON 对象");
    return result;
}
bool fund_code(std::string_view code) {
    return code.size()==6 && code.find_first_not_of("0123456789")==std::string_view::npos;
}
std::vector<std::string> parse_codes(const std::string& value,std::size_t maximum) {
    std::vector<std::string> result;
    for (std::size_t start=0;start<=value.size();) {
        const auto end=value.find(',',start);
        auto code=value.substr(start,end-start);
        auto first=code.find_first_not_of(" \t");
        if (first==std::string::npos) throw Error(422,"代码为空");
        code=code.substr(first,code.find_last_not_of(" \t")-first+1);
        if (!fund_code(code)) throw Error(422,"基金代码无效");
        if (std::find(result.begin(),result.end(),code)==result.end()) result.push_back(code);
        if (result.size()>maximum) throw Error(422,"代码数量超限");
        if (end==std::string::npos) break;
        start=end+1;
    }
    return result;
}
Principal require_principal(const Request& req,Pool* identity,bool admin) {
    if (!identity) throw Error(503,"身份服务未启用");
#if JKC_IDENTITY_ENABLED
    // Reuse the account service's token verifier, but never fetch a profile
    // through a session-only role. State, publication and expiry share a snapshot.
    std::string digest;
    try {digest=jkc::identity::bearer(req);}
    catch (const jkc::identity::Failure& error) {
        if (error.status==401) throw Error(401,"请先登录");
        throw Error(503,"会话核验暂不可用");
    }
    auto db=identity->acquire();
    auto session=db.exec(R"SQL(
        SELECT p.published,a.id,a.role
        FROM (SELECT NOT EXISTS(SELECT FROM jkc_identity.import_state WHERE NOT sealed) AS published) p
        LEFT JOIN jkc_identity.sessions s ON p.published AND s.digest=decode($1,'hex')
            AND s.expires_at>clock_timestamp()
        LEFT JOIN jkc_identity.accounts a ON a.id=s.account_id AND a.state='active'
            AND NOT EXISTS(SELECT FROM jkc_identity.account_closures c WHERE c.account_id=a.id)
    )SQL",{digest});
    if (session.size()!=1 || session.get(0,"published")!="t")
        throw Error(503,"身份库同步尚未完成");
    if (!session.maybe(0,"id")) throw Error(401,"请先登录");
    if (admin && session.get(0,"role")!="admin") throw Error(403,"权限不足");
    return Principal{session.get(0,"id"),session.get(0,"role")};
#else
    (void)req;
    (void)admin;
    throw Error(503,"身份服务未启用");
#endif
}
namespace {
bool allowed_headers(std::string value) {
    if (value.empty()) return true;
    for (char& c:value) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (std::size_t start=0;start<value.size();) {
        const auto end=value.find(',',start);
        auto field=value.substr(start,end-start);
        const auto first=field.find_first_not_of(" \t");
        if (first==std::string::npos) return false;
        field=field.substr(first,field.find_last_not_of(" \t")-first+1);
        if (field!="authorization" && field!="accept" && field!="content-type") return false;
        if (end==std::string::npos) break;
        start=end+1;
    }
    return true;
}
using Origins=std::set<std::string>;
Origins trusted_origins() {
    Origins result;
    auto* configured=std::getenv("JKC_PUBLIC_ORIGINS");
    if (!configured || !*configured) return result;
    std::string_view list=configured;
    if (list.size()>4096) throw std::invalid_argument("origin list too long");
    for (;;) {
        const auto end=list.find(',');
        const auto item=list.substr(0,end);
        if (!https_origin(item) || result.size()>=8 || !result.emplace(item).second)
            throw std::invalid_argument("invalid public origin");
        if (end==list.npos) return result;
        list.remove_prefix(end+1);
    }
}
void harden(const Request& req,Response& res,const Origins& origins) {
    res.set_header("Cache-Control","no-store");
    res.set_header("X-Content-Type-Options","nosniff");
    res.set_header("Vary",req.method=="OPTIONS"?
        "Origin, Access-Control-Request-Method, Access-Control-Request-Headers":"Origin");
    const auto origin=req.get_header_value("Origin");
    if (req.get_header_value_count("Origin")==1 && origins.contains(origin))
        res.set_header("Access-Control-Allow-Origin",origin);
}
}
void setup_http(Server& server) {
    server.set_keep_alive_timeout(4).set_keep_alive_max_count(64);
    server.set_read_timeout(8).set_write_timeout(15).set_payload_max_length(2*1024*1024);
    const auto origins=trusted_origins();
    server.set_pre_routing_handler([origins](const Request& req,Response& res) {
        using Result=Server::HandlerResponse;
        if (req.has_header("Origin")) {
            const auto origin=req.get_header_value("Origin");
            if (req.get_header_value_count("Origin")!=1 || !origins.contains(origin)) {
                send_error(res,403,"来源不受信任");
                return Result::Handled;
            }
        }
        if (req.method=="OPTIONS") {
            const auto method=req.get_header_value("Access-Control-Request-Method");
            const std::set<std::string> methods={"GET","POST","PUT","PATCH","DELETE","HEAD"};
            if (!req.path.starts_with("/api/v1/") || !req.has_header("Origin") ||
                !methods.contains(method) || req.get_header_value_count("Access-Control-Request-Method")!=1 ||
                req.get_header_value_count("Access-Control-Request-Headers")>1 ||
                !allowed_headers(req.get_header_value("Access-Control-Request-Headers"))) {
                send_error(res,403,"预检不通过");
            } else {
                res.status=204;
                res.set_header("Access-Control-Allow-Methods","GET, HEAD, POST, PUT, PATCH, DELETE, OPTIONS");
                res.set_header("Access-Control-Allow-Headers","Accept, Authorization, Content-Type");
                res.set_header("Access-Control-Max-Age","300");
            }
            return Result::Handled;
        }
        return Result::Unhandled;
    });
    server.set_exception_handler([](const Request&,Response& res,std::exception_ptr ptr) {
        try { std::rethrow_exception(ptr); }
        catch (const Error& e) { send_error(res,e.status,e.what()); }
        catch (const DbError&) { send_error(res,503,"数据服务暂不可用"); }
        catch (...) { send_error(res,500,"服务异常"); }
    });
    server.set_error_handler([](const Request&,Response& res) {
        if (res.body.empty()) send_error(res,res.status,res.status==404?"接口不存在":"请求未完成");
    });
    server.set_post_routing_handler([origins](const Request& req,Response& res) {
        harden(req,res,origins);
    });
}
void register_health(Server& server,Pool* market,Pool* identity,Pool* modules) {
    server.Get("/healthz",[](const Request&,Response& res) {send_json(res,{{"status","alive"}});});
    auto probe=[market,identity,modules](const Request& req,Response& res) {
        Json data={{"status","ok"}};
#if !JKC_IDENTITY_ONLY
        if (market) {
            auto db=market->acquire();
            Transaction tx(db);
            db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
            auto day=market_day(db);
            auto state=db.exec(R"SQL(
                SELECT EXISTS(SELECT 1 FROM fund_category c JOIN fund_info i USING(code)
                           WHERE c.category IN ('LOF','ETF') AND btrim(i.name)<>'') AS roster,
                    EXISTS(SELECT 1 FROM fund_daily d WHERE trade_date<=current_date AND
                            )SQL"+trade::dated_trade_sql+R"SQL() AS prices
            )SQL");
            tx.commit();
            if (state.get(0,"roster")!="t" || state.get(0,"prices")!="t")
                throw Error(503,"行情数据尚未就绪");
            data["latest_trading_date"]=day;
            data["market"]=true;
        }
#else
        (void)market;
#endif
        if (identity) {
            auto db=identity->acquire();
            if (!db.exec("SELECT FROM jkc_identity.import_state WHERE NOT sealed LIMIT 1").empty())
                throw Error(503,"身份库同步尚未完成");
            db.exec("SELECT a.id,a.role,a.state,s.digest,s.expires_at,c.account_id "
                    "FROM jkc_identity.accounts a LEFT JOIN jkc_identity.sessions s ON s.account_id=a.id "
                    "LEFT JOIN jkc_identity.account_closures c ON c.account_id=a.id LIMIT 0");
            data["identity"]=true;
        }
        if (modules) {
            auto db=modules->acquire();
            db.exec(R"SQL(
                SELECT g.id,f.id,a.id,e.rule_id,l.id FROM jkc_modules.formula_group g,
                  jkc_modules.formula f,jkc_modules.alert a,jkc_modules.alert_event e,
                  jkc_modules.admin_audit l LIMIT 0
            )SQL");
            data["modules"]=true;
        }
        if (req.path=="/readyz") send_json(res,data);
        else ok(res,data);
    };
    server.Get("/readyz",probe);
    server.Get("/api/v1/health",probe);
}
} // namespace jkc::api

#if !JKC_IDENTITY_ONLY
namespace jkc {
void register_api(httplib::Server& server,Pool& market,Pool* identity,Pool* modules,bool serves_public) {
    auto board=std::make_shared<api::Market>(market);
    if (serves_public) {
        api::register_funds(server,board,identity);
        api::register_stream(server,board);
        api::register_data(server,market);
    }
    if (modules) {
#if JKC_MODULES_ENABLED
        if (!identity) throw std::invalid_argument("modules require session verification");
        api::register_modules(server,board,*identity,*modules,serves_public);
#else
        throw std::invalid_argument("modules are not linked");
#endif
    }
}
} // namespace jkc
#endif
