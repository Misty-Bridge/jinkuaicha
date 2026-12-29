#include "internal.hpp"

namespace jkc::identity {
namespace {
using Request = httplib::Request;
using Response = httplib::Response;

struct Checked {
    std::string id;
    std::string stored;
    std::string session;
};
// No database connection or row lock is held during password verification.
Checked recheck(Pool& pool,const Request& req,const std::string& pw,bool admin) {
    Checked out{"","",bearer(req)};
    {
        auto db=pool.acquire();
        auto user=self(db,out.session,false);
        if (admin) {
            require(user.at("role")=="admin",403);
            require(features().admin,503);
        }
        out.id=user.at("id").get<std::string>();
        auto row=db.exec("SELECT password_hash FROM jkc_identity.accounts WHERE id=$1 AND state='active'",{out.id});
        require(!row.empty(),401);
        out.stored=row.get(0,"password_hash");
    }
    throttle(pool,"reauth",out.id,10);
    verify_password(pw,out.stored);
    return out;
}
Json lock_owner(Connection& db,const Checked& owner,bool admin) {
    auto user=self(db,owner.session,true);
    require(user.at("id")==owner.id && (!admin || user.at("role")=="admin"),401);
    require(!db.exec(R"(SELECT 1 FROM jkc_identity.accounts
        WHERE id=$1 AND password_hash=$2 AND state='active')",{owner.id,owner.stored}).empty(),401);
    return user;
}
void revoke_and_audit(Connection& db,const std::string& actor,const std::string& id,
                      const std::string& action,const std::string& old_role,const std::string& old_state,
                      const std::string& role,const std::string& state) {
    auto count=db.exec("DELETE FROM jkc_identity.sessions WHERE account_id=$1",{id}).affected();
    db.exec("DELETE FROM jkc_identity.recovery WHERE account_id=$1",{id});
    db.exec(R"(INSERT INTO jkc_identity.audit (
       event_id,actor_id,target_id,action,previous_role,previous_state,resulting_role,resulting_state,revoked_sessions)
       VALUES(gen_random_uuid(),$1,$2,$3,$4,$5,$6,$7,$8))",
       {actor,id,action,old_role,old_state,role,state,std::to_string(count)});
}
void change_password(const Request& req, Response& res, Pool& pool) {
    const auto data=body(req,{"current_password","password"});
    auto old=str(data,"current_password"), next=str(data,"password");
    require(old!=next);
    const auto owner=recheck(pool,req,old,false);
    const auto updated=new_hash(next);
    auto db=pool.acquire();
    Transaction tx(db);
    lock_owner(db,owner,false);
    db.exec("UPDATE jkc_identity.accounts SET password_hash=$2 WHERE id=$1",{owner.id,updated});
    revoke(db,owner.id);
    tx.commit();
    ok(res,{{"changed",true}});
}
void close_account(const Request& req,Response& res,Pool& pool) {
    auto data=body(req,{"current_password","confirm"});
    require(data.at("confirm").is_boolean() && data.at("confirm")==true);
    auto owner=recheck(pool,req,str(data,"current_password"),false);
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SELECT pg_advisory_xact_lock(183562,3)");
    auto user=lock_owner(db,owner,false);
    require(user.at("role")!="admin",409);
    db.exec(R"(INSERT INTO jkc_identity.account_closures(account_id,avatar_id)
        SELECT id,avatar_id FROM jkc_identity.accounts WHERE id=$1)",{owner.id});
    db.exec("UPDATE jkc_identity.accounts SET state='banned',password_hash=NULL,nickname='',avatar_id=NULL WHERE id=$1",{owner.id});
    db.exec("DELETE FROM jkc_identity.avatars WHERE account_id=$1",{owner.id});
    db.exec("DELETE FROM jkc_identity.settings WHERE account_id=$1",{owner.id});
    db.exec("DELETE FROM jkc_identity.watchlist WHERE account_id=$1",{owner.id});
    revoke_and_audit(db,owner.id,owner.id,"close","user","active","user","closed");
    tx.commit();
    ok(res,{{"closed",true},{"cleanup_pending",true}});
}
void directory(const Request& req,Response& res,Pool& pool) {
    auto hash=bearer(req);
    auto db=pool.acquire();
    Transaction tx(db);
    require(self(db,hash,true).at("role")=="admin",403);
    auto cursor=req.get_param_value("after");
    require(cursor.empty() || valid_uuid(cursor));
    auto rows=db.exec(R"(
       SELECT json_build_object('id',a.id,'role',a.role,
         'state',CASE WHEN c.account_id IS NOT NULL THEN 'closed' ELSE a.state END,
         'nickname',a.nickname,'created_at',a.created_at,'last_login',a.last_login) AS info
       FROM jkc_identity.accounts a
       LEFT JOIN jkc_identity.account_closures c ON c.account_id=a.id
       WHERE $1::uuid IS NULL OR a.id>$1 ORDER BY a.id LIMIT 50)",
       {cursor.empty()?std::nullopt:std::optional<std::string>(cursor)});
    Json result=Json::array();
    for (size_t i=0;i<rows.size();++i) result.push_back(rows.json(i,"info"));
    tx.commit();
    ok(res,result);
}
void manage(const Request& req,Response& res,Pool& pool) {
    const std::string id=req.matches[1].str();
    require(valid_uuid(id));
    auto data=body(req,{"action","current_password"});
    auto action=str(data,"action");
    auto owner=recheck(pool,req,str(data,"current_password"),true);
    require(id!=owner.id || action=="revoke",403);
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SELECT pg_advisory_xact_lock(183562,3)");
    lock_owner(db,owner,true);
    auto rows=db.exec(R"(SELECT role,state,password_hash IS NOT NULL AS has_password
        FROM jkc_identity.accounts a WHERE id=$1 AND NOT EXISTS
        (SELECT 1 FROM jkc_identity.account_closures c WHERE c.account_id=a.id)
        FOR UPDATE OF a)",{id});
    require(!rows.empty(),404);
    auto old_role=rows.get(0,"role"),old_state=rows.get(0,"state");
    auto role=old_role,state=old_state;
    if (action=="ban") state="banned";
    else if (action=="unban" && old_state=="banned") state=rows.get(0,"has_password")=="t"?"active":"pending";
    else if (action=="promote" && old_state=="active") role="admin";
    else if (action=="demote") role="user";
    else if (action!="revoke") throw Failure{400};
    db.exec("UPDATE jkc_identity.accounts SET state=$2,role=$3 WHERE id=$1",{id,state,role});
    revoke_and_audit(db,owner.id,id,action,old_role,old_state,role,state);
    tx.commit();
    ok(res,{{"id",id},{"role",role},{"state",state},{"revoked",true}});
}
} // namespace
void add_account(httplib::Server& server, Pool& pool) {
    server.Post("/api/v1/auth/password",guard(pool,change_password));
    server.Post("/api/v1/auth/close",guard(pool,close_account));
    server.Get("/api/v1/admin/users",guard(pool,directory));
    server.Post(R"(/api/v1/admin/users/([0-9a-f-]{36}))",guard(pool,manage));
}
} // namespace jkc::identity
