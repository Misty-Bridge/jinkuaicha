#include "modules.hpp"
#include "expression.hpp"
#include <limits>
#include <set>

namespace jkc::api {
namespace {
using Id=std::optional<std::string>;

std::string order(const Json& obj) {
    const auto& value=field(obj,"sort_order");
    if (!obj.contains("sort_order")) return "0";
    if (!value.is_number_integer() || value<0 || value>1000000)
        throw Error(422,"排序值无效");
    return value.dump();
}

Id group_id(const Json& obj) {
    const auto& value=field(obj,"group_id");
    if (value.is_null()) return std::nullopt;
    if (!value.is_number_integer() || value<1 ||
        (value.is_number_unsigned() && value.get<std::uint64_t>()>std::numeric_limits<std::int64_t>::max()))
        throw Error(422,"分组编号无效");
    return value.dump();
}

FormulaProgram compile(Connection& db,const std::string& user) {
    auto formulas=db.exec("SELECT name,expression FROM jkc_modules.formula WHERE user_id=$1 LIMIT 11",{user});
    FormulaProgram::Definitions definitions;
    for (std::size_t i=0;i<formulas.size();++i)
        definitions.emplace_back(formulas.get(i,"name"),formulas.get(i,"expression"));
    return FormulaProgram(definitions);
}

Json get(Connection& db,const std::string& user,const std::string& id) {
    return one(db.exec("SELECT to_jsonb(f)-'user_id' AS item FROM jkc_modules.formula f "
                       "WHERE user_id=$1 AND id=$2",{user,id}));
}

void save(const Features& f,const Request& req,Response& res,bool update,bool group) {
    auto user=require_principal(req,&f->identity).id;
    const auto id=update?identifier(req):"";
    auto obj=read_object(req,16384);
    if (group) allow_keys(obj,{"name","description","sort_order"});
    else allow_keys(obj,{"name","expression","description","group_id","sort_order"});
    auto db=f->store.acquire();
    Transaction txn(db);
    lock_rules(db,user);
    int version=0;
    if (update) {
        auto current=group?one(db.exec("SELECT to_jsonb(g)-'user_id' AS item FROM jkc_modules.formula_group g "
                                      "WHERE user_id=$1 AND id=$2",{user,id})):get(db,user,id);
        if (!group) {
            version=integer(req,"version",0,1,std::numeric_limits<int>::max());
            if (!version) throw Error(422,"请指定公式版本");
            if (current.at("version")!=version) throw Error(409,"版本已更新，请重新读取");
        }
        for (const auto& [k,v]:current.items()) if (!obj.contains(k)) obj[k]=v;
    }
    const auto name=required_text(obj,"name",100);
    const auto info=description(obj);
    const auto position=order(obj);
    Json item;
    try {
        if (group) {
            if (update) {
                item=one(db.exec(R"SQL(
                    UPDATE jkc_modules.formula_group AS g SET name=$3,description=$4,
                       sort_order=$5,updated_at=clock_timestamp() WHERE user_id=$1 AND id=$2
                    RETURNING to_jsonb(g)-'user_id' AS item
                )SQL",{user,id,name,info,position}));
            } else {
                if (db.exec("SELECT 1 FROM jkc_modules.formula_group WHERE user_id=$1 LIMIT 100",
                            {user}).size()>=100) throw Error(422,"分组数量已达上限");
                item=one(db.exec(R"SQL(
                    INSERT INTO jkc_modules.formula_group AS g(user_id,name,description,sort_order)
                    VALUES($1,$2,$3,$4) RETURNING to_jsonb(g)-'user_id' AS item
                )SQL",{user,name,info,position}));
            }
        } else {
            auto expression=required_text(obj,"expression",1000);
            const auto gid=group_id(obj);
            if (update) {
                item=one(db.exec(R"SQL(
                    UPDATE jkc_modules.formula AS f SET name=$3,description=$4,sort_order=$5,
                       group_id=$6,expression=$7,updated_at=clock_timestamp(),version=version+1
                    WHERE user_id=$1 AND id=$2 AND version=$8 RETURNING to_jsonb(f)-'user_id' AS item
                )SQL",{user,id,name,info,position,gid,expression,std::to_string(version)}));
            } else {
                item=one(db.exec(R"SQL(
                    INSERT INTO jkc_modules.formula AS f(user_id,name,description,sort_order,group_id,expression)
                    VALUES($1,$2,$3,$4,$5,$6) RETURNING to_jsonb(f)-'user_id' AS item
                )SQL",{user,name,info,position,gid,expression}));
            }
            // Validate the entire graph before committing a rename, edit or insert.
            compile(db,user);
        }
    } catch (const DbError& e) {
        if (e.sqlstate()=="23505") throw Error(409,"名称已存在");
        if (e.sqlstate()=="23503") throw Error(404,"分组不存在");
        throw;
    }
    txn.commit();
    ok(res,item);
}

void remove(const Features& f,const Request& req,Response& res,bool group) {
    auto user=require_principal(req,&f->identity).id;
    auto db=f->store.acquire();
    Transaction txn(db);
    lock_rules(db,user);
    Params keys={user,identifier(req)};
    if (group) {
        db.exec("UPDATE jkc_modules.formula SET group_id=NULL,version=version+1,updated_at=clock_timestamp() "
                "WHERE user_id=$1 AND group_id=$2",keys);
        if (db.exec("DELETE FROM jkc_modules.formula_group WHERE user_id=$1 AND id=$2",keys).affected()!=1)
            throw Error(404,"分组不存在");
    } else {
        if (db.exec("DELETE FROM jkc_modules.formula WHERE user_id=$1 AND id=$2",keys).affected()!=1)
            throw Error(404,"公式不存在");
        compile(db,user);
    }
    txn.commit();
    deleted(res);
}

void evaluate(const Features& f,const Request& req,Response& res) {
    const auto user=require_principal(req,&f->identity).id;
    const auto obj=read_object(req,16384);
    allow_keys(obj,{"codes"});
    const auto& list=field(obj,"codes");
    if (!list.is_array() || list.empty() || list.size()>200) throw Error(422,"一次可计算 1 至 200 个代码");
    std::set<std::string> codes;
    for (const auto& v:list) {
        if (!v.is_string() || !fund_code(v.get_ref<const std::string&>())) throw Error(422,"基金代码无效");
        codes.insert(v.get<std::string>());
    }
    auto program=[&] {
        auto db=f->store.acquire();
        return compile(db,user);
    }();
    auto board=f->market->snapshot();
    Json output=Json::object();
    for (const auto& code:codes) output[code]=program.evaluate(board->find(code).data);
    ok(res,output,board->meta);
}
} // namespace

void register_formulas(Server& server,const Features& f) {
    for (bool group:{false,true}) {
        const std::string base=group?"/api/v1/formulas/groups":"/api/v1/formulas";
        const auto path=base+R"(/([0-9]+))";
        server.Get(base,[f,group](const Request& req,Response& res) {
            const auto user=require_principal(req,&f->identity).id;
            auto db=f->store.acquire();
            ok(res,rows(db.exec(group?
                "SELECT to_jsonb(g)-'user_id' AS item FROM jkc_modules.formula_group g WHERE user_id=$1 ORDER BY sort_order,id":
                "SELECT to_jsonb(f)-'user_id' AS item FROM jkc_modules.formula f WHERE user_id=$1 ORDER BY sort_order,id",
                {user})));
        });
        server.Post(base,[f,group](const Request& req,Response& res) {save(f,req,res,false,group);});
        server.Put(path,[f,group](const Request& req,Response& res) {save(f,req,res,true,group);});
        server.Delete(path,[f,group](const Request& req,Response& res) {remove(f,req,res,group);});
    }
    server.Get(R"(/api/v1/formulas/([0-9]+))",[f](const Request& req,Response& res) {
        const auto user=require_principal(req,&f->identity).id;
        auto db=f->store.acquire();
        ok(res,get(db,user,identifier(req)));
    });
    server.Post("/api/v1/formulas/evaluate",[f](const Request& req,Response& res) {evaluate(f,req,res);});
}
} // namespace jkc::api
