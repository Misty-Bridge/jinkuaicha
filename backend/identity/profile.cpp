#include "internal.hpp"

namespace jkc::identity {
namespace {
using Request=httplib::Request;
using Response=httplib::Response;
template<typename Work>
void owned(const Request& req,Response& res,Pool& pool,bool lock,Work work) {
    auto sha=bearer(req);
    auto db=pool.acquire();
    Transaction tx(db);
    const auto id=self(db,sha,lock).at("id").get<std::string>();
    Json reply=work(db,id);
    tx.commit();
    ok(res,reply);
}
void edit(const Request& req,Response& res,Pool& pool) {
    auto name=nickname(body(req,{"nickname"}).at("nickname"));
    owned(req,res,pool,true,[&](Connection& db,const std::string& id) {
        db.exec("UPDATE jkc_identity.accounts SET nickname=$2 WHERE id=$1",{id,name});
        return self(db,bearer(req),false);
    });
}
void list(const Request& req,Response& res,Pool& pool) {
    owned(req,res,pool,false,[](Connection& db,const std::string& id) {
        const auto rows=db.exec(R"(SELECT fund_code FROM jkc_identity.watchlist
                       WHERE account_id=$1 ORDER BY added_at,fund_code)",{id});
        Json codes=Json::array();
        for(size_t i=0;i<rows.size();++i) codes.push_back({{"fund_code",rows.get(i,"fund_code")}});
        return codes;
    });
}
void add(const Request& req,Response& res,Pool& pool) {
    auto code=str(body(req,{"fund_code"}),"fund_code");
    require(valid_code(code));
    owned(req,res,pool,true,[&](Connection& db,const std::string& id) {
        auto row=db.exec(R"(INSERT INTO jkc_identity.watchlist(account_id,fund_code)
            VALUES ($1,$2) ON CONFLICT(account_id,fund_code) DO NOTHING)",{id,code});
        return Json{{"added",row.affected()==1},{"fund_code",code}};
    });
}
void remove(const Request& req,Response& res,Pool& pool) {
    const auto code=req.matches[1].str();
    require(valid_code(code));
    owned(req,res,pool,true,[&](Connection& db,const std::string& id) {
        auto row=db.exec("DELETE FROM jkc_identity.watchlist WHERE account_id=$1 AND fund_code=$2",{id,code});
        return Json{{"deleted",row.affected()==1}};
    });
}
void prefs(const Request& req,Response& res,Pool& pool) {
    owned(req,res,pool,false,[](Connection& db,const std::string& id){
        auto rows=db.exec("SELECT prefs FROM jkc_identity.settings WHERE account_id=$1",{id});
        if(rows.empty())return Json{{"dark_mode","light"},{"default_page","lof"},
            {"page_size",20},{"show_suspended",false},{"columns_config",nullptr}};
        auto value=rows.json(0,"prefs");
        check_settings(value);
        return value;
    });
}
void save(const Request& req,Response& res,Pool& pool) {
    auto settings=body(req,{"dark_mode","default_page","page_size","show_suspended","columns_config"});
    check_settings(settings);
    owned(req,res,pool,true,[&](Connection& db,const std::string& id) {
        db.exec(R"(INSERT INTO jkc_identity.settings(account_id,prefs) VALUES($1,$2::jsonb)
          ON CONFLICT(account_id) DO UPDATE SET prefs=excluded.prefs)",{id,settings.dump()});
        return settings;
    });
}
} // namespace
void add_profile(httplib::Server& server,Pool& pool) {
    server.Put("/api/v1/auth/me",guard(pool,edit));
    server.Patch("/api/v1/auth/me",guard(pool,edit));
    server.Get("/api/v1/watchlist",guard(pool,list));
    server.Post("/api/v1/watchlist",guard(pool,add));
    server.Delete(R"(/api/v1/watchlist/([0-9]{6}))",guard(pool,remove));
    server.Get("/api/v1/settings",guard(pool,prefs));
    server.Put("/api/v1/settings",guard(pool,save));
    add_avatar(server,pool);
}
} // namespace jkc::identity
