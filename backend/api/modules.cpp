#include "modules.hpp"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <thread>

namespace jkc::api {
Json rows(const Result& result) {
    Json out=Json::array();
    for (std::size_t i=0;i<result.size();++i) out.push_back(result.json(i,"item"));
    return out;
}
Json one(const Result& result) {
    if (result.empty()) throw Error(404,"记录不存在");
    return result.json(0,"item");
}
void deleted(Response& response) {
    send_json(response,{{"code",0},{"message","ok"},{"deleted",true},{"data",{{"deleted",true}}}});
}
void lock_rules(Connection& db,const std::string& owner) {
    db.exec("SELECT pg_advisory_xact_lock(hashtextextended($1,1347))",{owner});
}
std::string identifier(const Request& req) {
    auto id=req.matches[1].str();
    std::int64_t n=0;
    auto [end,error]=std::from_chars(id.data(),id.data()+id.size(),n);
    if (error!=std::errc{} || end!=id.data()+id.size() || n<=0)
        throw Error(422,"编号无效");
    return std::to_string(n);
}
std::string required_text(const Json& obj,const char* key,std::size_t max) {
    const auto& value=field(obj,key);
    if (!value.is_string()) throw Error(422,"缺少必要字段");
    const auto& text=value.get_ref<const std::string&>();
    const auto pos=text.find_first_not_of(" \t\n\r");
    if (pos==std::string::npos) throw Error(422,"字段不能为空");
    auto out=text.substr(pos,text.find_last_not_of(" \t\n\r")-pos+1);
    std::size_t length=0;
    for (unsigned char c:out) {
        if ((c&192)!=128) ++length;
        if (c<32 && c!='\t' && c!='\r' && c!='\n') throw Error(422,"不支持控制字符");
    }
    if (length>max) throw Error(422,"字段过长");
    return out;
}
std::optional<std::string> description(const Json& obj) {
    if (field(obj,"description").is_null() || field(obj,"description")=="") return std::nullopt;
    return required_text(obj,"description",500);
}
void allow_keys(const Json& obj,std::initializer_list<std::string_view> keys) {
    if (!obj.is_object() || obj.empty()) throw Error(422,"请输入内容");
    for (const auto& [k,_]:obj.items()) {
        if (std::find(keys.begin(),keys.end(),k)==keys.end()) throw Error(422,"不支持该字段");
    }
}
namespace {
bool enabled(const char* name) {
    auto p=std::getenv(name);
    if (!p || std::string_view(p)=="0") return false;
    if (std::string_view(p)=="1") return true;
    throw std::invalid_argument("invalid feature option");
}

struct Detector {
    std::jthread thread;
    explicit Detector(Features features) : thread([f=std::move(features)](std::stop_token token) {
        while (!token.stop_requested() && !stopping()) {
            try {
                evaluate_alerts(f);
                ++f->detector->scans;
                f->detector->last_ok=true;
            } catch (...) {
                ++f->detector->failures;
                f->detector->last_ok=false;
            }
            for (int i=0;i<40 && !token.stop_requested() && !stopping();++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
    }) {}
};
}

void register_modules(Server& server,const PublicMarket& market,Pool& identity,Pool& store,bool serves_public) {
    auto features=std::make_shared<Modules>(Modules{identity,store,market,serves_public,
        enabled("JKC_ALERT_EVALUATION"),enabled("JKC_ADMIN_CACHE_CLEAR"),
        enabled("JKC_ADMIN_MV_REFRESH"),nullptr});
    if (features->refresh) {
        auto dsn=std::getenv("JKC_MAINTENANCE_DATABASE_URL");
        if (!dsn || !*dsn) throw std::invalid_argument("dedicated maintenance role required");
        features->maintenance=std::make_unique<Pool>(dsn,1);
        auto original=market->pool().acquire();
        auto operation=features->maintenance->acquire();
        auto a=original.exec("SELECT current_database() AS db,current_user AS role");
        auto b=operation.exec("SELECT current_database() AS db,current_user AS role,rolsuper "
                              "FROM pg_roles WHERE rolname=current_user");
        if (a.get(0,"db")!=b.get(0,"db") || a.get(0,"role")==b.get(0,"role") || b.get(0,"rolsuper")!="f")
            throw std::invalid_argument("maintenance role mismatch");
    }
    register_formulas(server,features);
    register_admin(server,features);
    register_alerts(server,features);
    auto detector=features->evaluate?std::make_shared<Detector>(features):nullptr;
    server.Get("/api/v1/modules/capabilities",[features,detector](const Request& req,Response& res) {
        const auto user=require_principal(req,&features->identity);
        ok(res,{{"formulas",true},{"alerts",true},{"evaluation",bool(detector)},{"outbound",false},
                {"admin",user.role=="admin"}});
    });
}
} // namespace jkc::api
