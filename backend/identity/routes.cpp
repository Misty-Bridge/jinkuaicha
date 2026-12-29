#include "internal.hpp"
#include <algorithm>
#include <cctype>
#include <vector>

namespace jkc::identity {
void require_published(Pool& pool) {
    auto db=pool.acquire();
    require(db.exec("SELECT FROM jkc_identity.import_state WHERE NOT sealed").empty(),503);
}
namespace {
constexpr auto public_user = R"(
    SELECT json_build_object('id',a.id,'email',a.email,'nickname',a.nickname,
       'role',a.role,'has_avatar',a.avatar_id IS NOT NULL,'created_at',a.created_at,
       'last_sign_in_at',a.last_login) AS profile
    FROM jkc_identity.accounts a JOIN jkc_identity.sessions s ON a.id=s.account_id
    WHERE s.digest=decode($1,'hex') AND s.expires_at>clock_timestamp()
      AND a.state='active' AND NOT EXISTS
        (SELECT 1 FROM jkc_identity.account_closures c WHERE c.account_id=a.id)
)";
std::string media(const httplib::Request& req) {
    require(req.get_header_value_count("Content-Type")==1,415);
    auto ct=req.get_header_value("Content-Type");
    ct=ct.substr(0,ct.find(';'));
    while(!ct.empty() && ct.back()==' ') ct.pop_back();
    std::transform(ct.begin(),ct.end(),ct.begin(),[](unsigned char c){return std::tolower(c);});
    return ct;
}
void check_keys(const Json& j) {
    if (j.is_object()) {
        for(auto i=j.begin();i!=j.end();++i) {
            require(i.key()!="__proto__" && i.key()!="prototype" && i.key()!="constructor");
            check_keys(i.value());
        }
    } else if (j.is_array()) {
        for(const auto& item : j) check_keys(item);
    }
}
void login(const httplib::Request& req,httplib::Response& res,Pool& pool) {
    const auto data=body(req,{"email","password"});
    const auto email=normalize_email(str(data,"email"));
    const auto pw=str(data,"password");
    throttle(pool,"login",email,12);
    std::string stored;
    {
        auto db=pool.acquire();
        auto rows=db.exec("SELECT password_hash FROM jkc_identity.accounts WHERE email=$1 AND state='active'",{email});
        if (!rows.empty()) stored=rows.get(0,"password_hash");
    }
    verify_password(pw,stored);
    auto replacement=legacy_password(stored)?hash_verified(pw):stored;
    const auto token=secret(), sha=digest(token);
    auto db=pool.acquire();
    Transaction tx(db);
    auto users=db.exec(R"(
        UPDATE jkc_identity.accounts a SET last_login=clock_timestamp(),password_hash=$3
        WHERE email=$1 AND state='active' AND password_hash=$2
          AND NOT EXISTS(SELECT 1 FROM jkc_identity.account_closures WHERE account_id=a.id)
        RETURNING id)",{email,stored,replacement});
    require(!users.empty(),401);
    const auto uid=users.get(0,"id");
    db.exec(R"(DELETE FROM jkc_identity.sessions WHERE account_id=$1 AND
                (expires_at<=clock_timestamp() OR digest IN
                 (SELECT digest FROM jkc_identity.sessions WHERE account_id=$1
                  ORDER BY expires_at DESC,digest OFFSET 9)))",{uid});
    const auto issued=db.exec(R"(
        INSERT INTO jkc_identity.sessions(digest,account_id,expires_at)
        VALUES(decode($1,'hex'),$2,clock_timestamp()+interval '24 hours')
        RETURNING to_char(expires_at AT TIME ZONE 'UTC','YYYY-MM-DD"T"HH24:MI:SS.MS"Z"') AS expiry)",{sha,uid});
    auto user=self(db,sha,false);
    tx.commit();
    ok(res,{{"user",user},{"token",token},{"expires_at",issued.get(0,"expiry")}});
}
void logout(const httplib::Request& req,httplib::Response& res,Pool& pool) {
    const auto hash=bearer(req);
    auto db=pool.acquire();
    require(db.exec("DELETE FROM jkc_identity.sessions WHERE digest=decode($1,'hex')",{hash}).affected()==1,401);
    ok(res,{{"logged_out",true}});
}
} // namespace

Features features() {
    const bool mail=enabled("JKC_IDENTITY_MAIL");
    return {mail,mail && enabled("JKC_IDENTITY_SIGNUP"),
        has_png() && enabled("JKC_IDENTITY_AVATARS"), enabled("JKC_IDENTITY_ADMIN_WRITE")};
}
void throttle(Pool& pool,std::string_view action,const std::string& scope,int limit) {
    auto db=pool.acquire();
    const auto key=digest(std::string(action)+"\n"+scope);
    // Expired rows are retired in small batches without holding request locks.
    db.exec(R"(DELETE FROM jkc_identity.throttle WHERE bucket IN
        (SELECT bucket FROM jkc_identity.throttle WHERE until_at<now()
         ORDER BY until_at LIMIT 16 FOR UPDATE SKIP LOCKED))");
    auto r=db.exec(R"(
        INSERT INTO jkc_identity.throttle AS t(bucket,until_at,hits)
        VALUES(decode($1,'hex'),now()+interval '10 min',1)
        ON CONFLICT(bucket) DO UPDATE SET hits=CASE WHEN t.until_at<=now() THEN 1 ELSE t.hits+1 END,
        until_at=CASE WHEN t.until_at<=now() THEN excluded.until_at ELSE t.until_at END
        WHERE t.until_at<=now() OR t.hits<$2::integer RETURNING hits)",{key,std::to_string(limit)});
    require(!r.empty(),429);
}
Json parse_json(std::string_view data, size_t max_size, int max_depth) {
    require(data.size()<=max_size,413);
    std::vector<std::set<std::string>> fields;
    const auto callback=[&](int depth,Json::parse_event_t event,Json& parsed){
        require(depth<=max_depth);
        if (event==Json::parse_event_t::object_start) fields.emplace_back();
        if (event==Json::parse_event_t::key) {
            require(!fields.empty() && fields.back().insert(parsed.get<std::string>()).second);
        }
        if (event==Json::parse_event_t::object_end) fields.pop_back();
        if (parsed.is_string()) require(parsed.get_ref<const std::string&>().find('\0')==std::string::npos);
        return true;
    };
    auto ret=Json::parse(data,callback);
    require(ret.is_object());
    return ret;
}
Json body(const httplib::Request& req,std::initializer_list<std::string_view> required) {
    require(media(req)=="application/json",415);
    auto data=parse_json(req.body,32768);
    require(data.size()==required.size());
    for(auto key:required) require(data.contains(std::string(key)));
    return data;
}
std::string str(const Json& data,const char* k) {
    require(data.contains(k) && data.at(k).is_string());
    return data.at(k).get<std::string>();
}
void check_settings(const Json& prefs) {
    require(prefs.is_object() && prefs.size()==5 && prefs.contains("columns_config")
        && prefs.contains("page_size") && prefs["page_size"].is_number_integer()
        && prefs["page_size"]>=10 && prefs["page_size"]<=100
        && prefs.contains("show_suspended") && prefs["show_suspended"].is_boolean());
    const auto mode=str(prefs,"dark_mode"), page=str(prefs,"default_page");
    require(mode=="light" || mode=="dark" || mode=="auto");
    require(!page.empty() && page.size()<=64 && page.find_first_not_of(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")==page.npos);
    const auto& config=prefs.at("columns_config");
    require(config.is_null() || config.is_object() || config.is_array());
    check_keys(config);
}
Json self(Connection& db,const std::string& hash,bool lock) {
    auto users=db.exec(std::string(public_user)+(lock?" FOR UPDATE OF a":""),{hash});
    require(!users.empty(),401);
    if(lock) {
        // Re-read the session after the account lock. Concurrent logout, ban or
        // password rotation cannot authorize a new mutation with a stale snapshot.
        require(!db.exec(R"(SELECT 1 FROM jkc_identity.sessions WHERE digest=decode($1,'hex')
                   AND expires_at>clock_timestamp() FOR UPDATE)",{hash}).empty(),401);
    }
    return users.json(0,"profile");
}
void revoke(Connection& db,const std::string& id) {
    db.exec("DELETE FROM jkc_identity.sessions WHERE account_id=$1",{id});
    db.exec("DELETE FROM jkc_identity.recovery WHERE account_id=$1",{id});
}
void ok(httplib::Response& res,const Json& doc) {
    send_json(res,{{"code",0},{"message","success"},{"data",doc}});
}
httplib::Server::Handler guard(Pool& db, Handler route) {
    return [&db,route=std::move(route)](const httplib::Request& request, httplib::Response& res) {
        res.set_header("Cache-Control","no-store");
        res.set_header("X-Content-Type-Options","nosniff");
        res.set_header("Referrer-Policy","no-referrer");
        try {
            require(request.params.empty() || (request.method=="GET" && request.path=="/api/v1/admin/users"
                && request.params.size()==1 && request.has_param("after")));
            require_published(db);
            route(request,res,db);
        } catch(const Failure& e) {
            const char* label="invalid request";
            switch(e.status) {
                case 401:label="unauthorized";break;
                case 403:label="forbidden";break;
                case 404:label="not found";break;
                case 409:label="conflict";break;
                case 413:label="body too large";break;
                case 415:label="unsupported media type";break;
                case 429:label="too many requests";break;
                case 503:label="unavailable";break;
            }
            send_error(res,e.status,label);
        } catch(const Json::exception&) {send_error(res,400,"invalid request");}
          catch(const DbError& e) {
            if(e.sqlstate()=="23505") send_error(res,409,"conflict");
            else send_error(res,503,"unavailable");
        } catch(...) {send_error(res,503,"unavailable");}
    };
}
} // namespace jkc::identity

namespace jkc {
std::optional<Principal> authenticate(const httplib::Request& req, Pool& pool) {
    try {
        identity::require_published(pool);
        auto hash=identity::bearer(req);
        auto db=pool.acquire();
        auto user=identity::self(db,hash,false);
        return Principal{user.at("id").get<std::string>(),user.at("role").get<std::string>()};
    } catch(const identity::Failure&) {return std::nullopt;}
}
void register_identity(httplib::Server& server, Pool& pool) {
    using namespace identity;
    server.Post("/api/v1/auth/login",guard(pool,login));
    server.Post("/api/v1/auth/logout",guard(pool,logout));
    server.Get("/api/v1/auth/me",guard(pool,[](const httplib::Request& req,httplib::Response& res,Pool& p){
        auto hash=bearer(req);
        auto db=p.acquire();
        ok(res,self(db,hash,false));
    }));
    add_account(server,pool);
    add_profile(server,pool);
    add_challenges(server,pool);
}
} // namespace jkc
