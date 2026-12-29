#include "alert_rules.hpp"
#include <set>

namespace jkc::api {
AlertCondition::AlertCondition(const Json& c) {
    static const std::set<std::string> fields{
        "price","close","nav","premium_rate","turnover_rate","change_pct","amount","volume"};
    static const std::set<std::string> operations{">",">=","<","<=","==","!="};
    allow_keys(c,{"op","conditions"});
    const auto& op=field(c,"op");
    const auto& items=field(c,"conditions");
    if ((op!="and" && op!="or") || !items.is_array() || items.empty() || items.size()>8)
        throw Error(422,"请选择 and/or 与 1 至 8 个预警条件");
    conjunction=op=="and";
    for (const auto& item:items) {
        allow_keys(item,{"field","op","value"});
        auto name=required_text(item,"field",32),cmp=required_text(item,"op",2);
        const auto& value=field(item,"value");
        if (!fields.count(name) || !operations.count(cmp) || !finite_number(value))
            throw Error(422,"预警字段、条件或数值无效");
        predicates.push_back({name,cmp,value.get<double>()});
    }
}

bool AlertCondition::matches(const Json& row) const {
    for (const auto& p:predicates) {
        const auto& n=field(row,p.name.c_str());
        if (!finite_number(n)) {
            if (conjunction) return false;
            continue;
        }
        const double v=n.get<double>();
        const bool ok=p.op==">"?v>p.value:p.op==">="?v>=p.value:p.op=="<"?v<p.value:
                      p.op=="<="?v<=p.value:p.op=="=="?v==p.value:v!=p.value;
        if (conjunction!=ok) return ok;
    }
    return conjunction;
}

namespace {
bool active(const Json& obj) {
    const auto& value=field(obj,"is_active");
    if (!value.is_boolean()) throw Error(422,"预警状态须为布尔值");
    return value.get<bool>();
}

void create(const Features& f,const Request& req,Response& res) {
    const auto user=require_principal(req,&f->identity).id;
    const auto body=read_object(req,8192);
    allow_keys(body,{"name","fund_code","condition","email","is_active"});
    const auto name=required_text(body,"name",100);
    const auto& code=field(body,"fund_code");
    if (!code.is_null() && (!code.is_string() || !fund_code(code.get_ref<const std::string&>())))
        throw Error(422,"基金代码无效");
    const auto& condition=field(body,"condition");
    (void)AlertCondition(condition);
    if (!field(body,"email").is_null() && field(body,"email")!="")
        throw Error(503,"预警邮件暂未开放");
    bool enabled=!body.contains("is_active") || active(body);
    auto db=f->store.acquire();
    Transaction tx(db);
    lock_rules(db,user);
    auto rule=db.exec(R"SQL(
        INSERT INTO jkc_modules.alert AS a(user_id,name,fund_code,condition,is_active)
        SELECT $1,$2,$3,$4::jsonb,$5::boolean
        WHERE (SELECT count(*) FROM jkc_modules.alert WHERE user_id=$1)<100
        RETURNING to_jsonb(a)-'user_id' AS item
    )SQL",{user,name,code.is_null()?std::nullopt:std::make_optional(code.get<std::string>()),
           condition.dump(),enabled?"true":"false"});
    if (rule.empty()) throw Error(422,"每人最多保存 100 条预警");
    tx.commit();
    ok(res,one(rule));
}
} // namespace

void register_alerts(Server& server,const Features& f) {
    server.Get("/api/v1/alerts",[f](const Request& req,Response& res) {
        auto user=require_principal(req,&f->identity).id;
        auto db=f->store.acquire();
        ok(res,rows(db.exec("SELECT to_jsonb(a)-'user_id' AS item FROM jkc_modules.alert a "
                            "WHERE user_id=$1 ORDER BY id DESC LIMIT 100",{user})),
            {{"evaluation",f->evaluate},{"outbound",false}});
    });
    server.Get("/api/v1/alerts/events",[f](const Request& req,Response& res) {
        auto user=require_principal(req,&f->identity).id;
        auto limit=integer(req,"limit",50,1,100);
        auto db=f->store.acquire();
        ok(res,rows(db.exec("SELECT to_jsonb(e)-'user_id' AS item FROM jkc_modules.alert_event e "
                            "WHERE user_id=$1 ORDER BY created_at DESC,rule_id DESC LIMIT $2",
                            {user,std::to_string(limit)})));
    });
    server.Post("/api/v1/alerts",[f](const Request& req,Response& res) {create(f,req,res);});
    server.Put(R"(/api/v1/alerts/([0-9]+)/toggle)",[f](const Request& req,Response& res) {
        auto user=require_principal(req,&f->identity).id;
        auto body=read_object(req,1024);
        allow_keys(body,{"is_active"});
        auto db=f->store.acquire();
        ok(res,one(db.exec(R"SQL(
            UPDATE jkc_modules.alert AS a SET is_active=$3,
                version=CASE WHEN is_active=$3 THEN version ELSE version+1 END,
                updated_at=CASE WHEN is_active=$3 THEN updated_at ELSE clock_timestamp() END
            WHERE user_id=$1 AND id=$2 RETURNING to_jsonb(a)-'user_id' AS item
        )SQL",{user,identifier(req),active(body)?"true":"false"})));
    });
    server.Delete(R"(/api/v1/alerts/([0-9]+))",[f](const Request& req,Response& res) {
        auto user=require_principal(req,&f->identity).id;
        auto db=f->store.acquire();
        if (db.exec("DELETE FROM jkc_modules.alert WHERE user_id=$1 AND id=$2",
                    {user,identifier(req)}).affected()!=1) throw Error(404,"预警不存在");
        deleted(res);
    });
}
} // namespace jkc::api
