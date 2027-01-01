#include "../internal.hpp"
#include "../mail.hpp"
#include <crypt.h>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <thread>
#include <future>
#include <atomic>

namespace {
using namespace jkc;
using namespace jkc::identity;
using namespace std::chrono_literals;
int checks=0;
void test(bool ok,int line) {
    if(!ok) throw std::runtime_error("check line "+std::to_string(line));
    ++checks;
}
#define CHECK(x) test((x),__LINE__)
std::string env(const char* key) {
    auto p=std::getenv(key);
    return p ? p : "";
}
struct Local {
    Pool pool;
    Pool fixture{"dbname=postgres",1};
    Pool mail{"dbname=postgres user=jkc_mail_test",2};
    httplib::Server server;
    std::thread worker;
    Local():pool("dbname=postgres user=jkc_http_test",2){
        register_identity(server,pool);
        server.new_task_queue=[] {return new httplib::ThreadPool(4);};
        CHECK(server.bind_to_port("127.0.0.1",28081));
        worker=std::thread([this]{server.listen_after_bind();});
    }
    ~Local() {server.stop();if(worker.joinable()) worker.join();}
    Result query(std::string_view sql,const Params& params={}) {
        auto c=fixture.acquire();
        return c.exec(sql,params);
    }
};
struct Requester {
    std::string token;
    httplib::Result request(const std::string& action,std::string path,std::string payload="",
                            std::string type="application/json", bool dup=false) const {
        httplib::Client client("127.0.0.1",28081);
        client.set_connection_timeout(3s);
        client.set_read_timeout(6s);
        httplib::Headers h;
        if(!token.empty())h.emplace("Authorization","Bearer "+token);
        if(dup)h.emplace("Authorization","Bearer "+token);
        auto endpoint="/api/v1/"+path;
        if(action=="GET")return client.Get(endpoint,h);
        if(action=="DELETE")return client.Delete(endpoint,h);
        if(action=="PUT")return client.Put(endpoint,h,payload,type);
        if(action=="PATCH")return client.Patch(endpoint,h,payload,type);
        return client.Post(endpoint,h,payload,type);
    }
    Json api(const std::string& method,const std::string& path,Json body=nullptr,int status=200) const {
        auto r=request(method,path,body.is_null()?"":body.dump());
        if(!r || r->status!=status) {
            auto route=path.substr(0,path.find('?',0));
            std::cerr<<"HTTP outcome "<<route.substr(0,14)<<" expected "<<status<<" got "<<(r?r->status:0)<<"\n";
            throw std::runtime_error("request status");
        }
        CHECK(r->get_header_value("Cache-Control")=="no-store");
        CHECK(r->get_header_value("Content-Type").starts_with("application/json"));
        auto doc=Json::parse(r->body);
        CHECK(doc.at("code")== (status==200?0:status));
        if(status!=200) {
            CHECK(!doc.contains("data") && !doc.contains("token"));
            return {};
        }
        return doc.at("data");
    }
};
Json auth(const std::string& email,const std::string& password) {
    return {{"email",email},{"password",password}};
}
std::string png() {
    // Transparent test pixel.
    const unsigned char bytes[]={137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,1,0,0,0,1,8,6,0,0,0,31,21,196,137,0,0,0,11,73,68,65,84,120,156,99,96,0,2,0,0,5,0,1,122,94,171,63,0,0,0,0,73,69,78,68,174,66,96,130};
    return std::string(reinterpret_cast<const char*>(bytes),sizeof(bytes));
}
void run(Local& t) {
    t.query("INSERT INTO jkc_identity.import_state(revision,sealed) VALUES(sha256('synthetic'::bytea),true)");
    Requester guest,user,second,admin;
    auto password=secret(),next=secret();
    auto create=[&](std::string label,std::string role,std::optional<std::string> hash,std::string state){
        return t.query("INSERT INTO jkc_identity.accounts(id,email,nickname,role,password_hash,state) VALUES(gen_random_uuid(),$1,$2,$3,$4,$5) RETURNING id",
            {label+"@example.invalid",label,role,hash,state}).get(0,"id");
    };
    const auto legacy=secret().substr(0,8);
    std::string encrypted=crypt(legacy.c_str(),("$2b$04$"+secret().substr(0,22)).c_str());
    const auto uid=create("one","user",encrypted,"active"),aid=create("manager","admin",new_hash(password),"active");
    create("pending","user",std::nullopt,"pending");
    create("disabled","user",new_hash(password),"banned");
    const std::string email="one@example.invalid";
    CHECK(!guest.api("GET","auth/capabilities").at("registration").get<bool>());
    guest.api("POST","auth/register",auth(email,password),403);
    guest.api("POST","auth/reset",Json::object(),503);
    guest.api("POST","auth/recover",{{"email",email}},503);
    guest.api("GET","auth/me",nullptr,401);
    guest.api("POST","auth/login",auth(email,password),401);
    guest.api("POST","auth/login",auth("pending@example.invalid",password),401);
    guest.api("POST","auth/login",auth("disabled@example.invalid",password),401);
    guest.api("POST","auth/login",auth("nobody@example.invalid",password),401);
    guest.api("POST","auth/login",auth("a b@example.invalid",password),400);
    guest.api("POST","auth/login",{{"email",email},{"password",password},{"id",aid}},400);
    CHECK(guest.request("POST","auth/login",R"({"email":"x","email":"y","password":""})")->status==400);
    CHECK(guest.request("POST","auth/login","{}","text/plain")->status==415);
    auto signedin=guest.api("POST","auth/login",auth(" ONE@EXAMPLE.INVALID ",legacy));
    CHECK(signedin.at("user").at("id")==uid && signedin.at("user").at("role")=="user");
    user.token=signedin.at("token").get<std::string>();
    CHECK(token_shape(user.token));
    CHECK(t.query("SELECT password_hash FROM jkc_identity.accounts WHERE id=$1",{uid}).get(0,"password_hash").starts_with("$argon2id$"));
    CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.sessions WHERE digest=decode($1,'hex')",{digest(user.token)}).get(0,"n")=="1");
    second.token=guest.api("POST","auth/login",auth(email,legacy)).at("token").get<std::string>();
    CHECK(second.token!=user.token);
    CHECK(user.request("GET","auth/me","","application/json",true)->status==401);
    CHECK(!user.api("GET","auth/me").contains("token"));
    auto renamed=user.api("PATCH","auth/me",{{"nickname","  测试  "}});
    CHECK(renamed.at("nickname")=="测试");
    user.api("PUT","auth/me",{{"nickname","<a>"}},400);
    user.api("PUT","auth/me",{{"nickname",std::string(33,'x')}},400);
    user.api("GET","admin/users",nullptr,403);
    user.api("GET","watchlist?user_id=1",nullptr,400);
    user.api("POST","watchlist",{{"fund_code","10001"}},400);
    user.api("POST","watchlist",{{"fund_code","100001"},{"user_id",uid}},400);
    CHECK(user.api("POST","watchlist",{{"fund_code","100001"}}).at("added")==true);
    CHECK(user.api("POST","watchlist",{{"fund_code","100001"}}).at("added")==false);
    CHECK(user.api("GET","watchlist").size()==1);
    auto cfg=user.api("GET","settings");
    cfg["dark_mode"]="auto";cfg["columns_config"]=Json::array({"a","b"});
    CHECK(user.api("PUT","settings",cfg)==cfg);
    CHECK(second.api("GET","settings")==cfg);
    cfg["columns_config"]=Json{{"constructor",true}};
    user.api("PUT","settings",cfg,400);
    admin.token=guest.api("POST","auth/login",auth("manager@example.invalid",password)).at("token").get<std::string>();
    CHECK(admin.api("GET","watchlist").empty());
    CHECK(admin.api("GET","settings").at("dark_mode")=="light");
    CHECK(admin.api("GET","admin/users").size()==4);
    admin.api("GET","admin/users?after=invalid",nullptr,400);
    CHECK(admin.api("GET","admin/users?after="+uid).size()<=3);
    Json ban={{"action","ban"},{"current_password",password}};
    admin.api("POST","admin/users/"+uid,ban,503);
    user.api("GET","auth/avatar",nullptr,503);
    if(has_png()) {
        setenv("JKC_IDENTITY_AVATARS","1",1);
        user.api("GET","auth/avatar",nullptr,404);
        CHECK(user.request("PUT","auth/avatar","fake","image/png")->status==400);
        CHECK(user.request("PUT","auth/avatar",png()+"x","image/png")->status==400);
        CHECK(user.request("PUT","auth/avatar",png(),"image/png")->status==200);
        auto result=user.request("GET","auth/avatar");
        CHECK(result && result->status==200 && result->get_header_value("Content-Type")=="image/png");
        CHECK(cleaned_png(result->body)==result->body);
        admin.api("GET","auth/avatar",nullptr,404);
        auto dir=env("PGHOST")+"/avatars";
        std::filesystem::create_directory(dir);
        setenv("JKC_AVATAR_DIRECTORY",dir.c_str(),1);
        std::filesystem::permissions(dir,std::filesystem::perms::owner_all);
        auto staged=user.request("GET","auth/avatar");
        CHECK(staged && staged->status==200 && staged->body==result->body);
        admin.api("GET","auth/avatar",nullptr,404);
        CHECK(user.request("PUT","auth/avatar",png(),"image/png")->status==200);
        CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.avatars").get(0,"n")=="0");
        auto stream=user.request("GET","auth/avatar");
        CHECK(stream && stream->status==200 && stream->body==result->body);
        CHECK(user.request("PUT","auth/avatar",png(),"image/png")->status==200);
        CHECK(std::distance(std::filesystem::directory_iterator(dir),std::filesystem::directory_iterator{})==1);
        CHECK(user.api("GET","auth/me").at("has_avatar")==true);
        std::filesystem::permissions(dir,std::filesystem::perms::group_read,std::filesystem::perm_options::add);
        user.api("GET","auth/avatar",nullptr,503);
        std::filesystem::permissions(dir,std::filesystem::perms::owner_all);
    }
    CHECK(user.api("DELETE","watchlist/100001").at("deleted")==true);
    CHECK(user.api("DELETE","watchlist/100001").at("deleted")==false);
    user.api("POST","auth/password",{{"current_password",legacy},{"password",next}});
    second.api("GET","auth/me",nullptr,401);
    user.api("GET","auth/me",nullptr,401);
    guest.api("POST","auth/login",auth(email,legacy),401);
    user.token=guest.api("POST","auth/login",auth(email,next)).at("token").get<std::string>();
    setenv("JKC_IDENTITY_ADMIN_WRITE","1",1);
    admin.api("POST","admin/users/"+aid,ban,403);
    admin.api("POST","admin/users/"+uid,ban);
    user.api("GET","auth/me",nullptr,401);
    guest.api("POST","auth/login",auth(email,next),401);
    ban["action"]="unban";
    admin.api("POST","admin/users/"+uid,ban);
    user.token=guest.api("POST","auth/login",auth(email,next)).at("token").get<std::string>();
    setenv("JKC_IDENTITY_MAIL","1",1);
    setenv("JKC_IDENTITY_SIGNUP","1",1);
    guest.api("POST","auth/register",auth(email,password),503);
    int delivered=0;
    std::string token,recipient;
    bool verification=false;
    MailResult transport=MailResult::accepted;
    auto sender=[&](const std::string& dest,bool signup,const std::string& proof) {
        token=proof;
        recipient=dest;
        verification=signup;
        ++delivered;
        std::string message=verification_message("system@example.invalid",dest,signup,proof);
        CHECK(token_shape(proof));
        CHECK(message.find(std::string("/classic#")+(signup?"verify=":"reset=")+proof)!=message.npos);
        CHECK(message.find("?token=")==message.npos);
        return transport;
    };
    CHECK(deliver_one(t.mail,6,sender)==MailResult::exhausted);
    t.query("INSERT INTO jkc_identity.mail_allowance(daily_attempts,total_attempts,valid_until) VALUES(6,10,now()+interval '1 day')");
    CHECK(deliver_one(t.mail,6,sender)==MailResult::exhausted);
    t.query("UPDATE jkc_identity.mail_allowance SET exclusive=true");
    t.query("UPDATE jkc_identity.import_state SET sealed=false");
    CHECK(deliver_one(t.mail,6,sender)==MailResult::exhausted);
    guest.api("POST","auth/login",auth(email,password),503);
    CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.mail_health").get(0,"n")=="0");
    t.query("DELETE FROM jkc_identity.import_state");
    CHECK(deliver_one(t.mail,6,sender)==MailResult::exhausted);
    guest.api("POST","auth/login",auth(email,password),503);
    t.query("INSERT INTO jkc_identity.import_state(revision,sealed) VALUES(sha256('synthetic'::bytea),true)");
    t.query("INSERT INTO jkc_identity.mail_budget(day,attempts) VALUES((now() AT TIME ZONE 'Asia/Shanghai')::date-1,4)");
    CHECK(deliver_one(t.mail,6,sender)==MailResult::idle);
    const std::string fresh="fresh@example.invalid";
    CHECK(guest.api("POST","auth/register",auth(fresh,password)).at("accepted")==true);
    CHECK(guest.api("POST","auth/register",auth(email,password)).at("accepted")==true);
    CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.enrollment").get(0,"n")=="1");
    CHECK(deliver_one(t.mail,6,sender)==MailResult::accepted);
    CHECK(delivered==1 && verification && recipient==fresh);
    CHECK(deliver_one(t.mail,6,sender)==MailResult::idle);
    CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.enrollment WHERE digest=decode($1,'hex') AND delivery='accepted'",{digest(token)}).get(0,"n")=="1");
    Json verify={{"password",password},{"token",token}};
    CHECK(guest.api("POST","auth/verify",verify).at("verified")==true);
    guest.api("POST","auth/verify",verify,401);
    guest.api("POST","auth/login",auth(fresh,password));
    CHECK(guest.api("POST","auth/recover",{{"email",email}})==guest.api("POST","auth/recover",{{"email","absent@example.invalid"}}));
    transport=MailResult::offline;
    CHECK(deliver_one(t.mail,6,sender)==MailResult::offline);
    CHECK(!verification && recipient==email);
    CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.recovery WHERE delivery='queued' AND digest IS NULL").get(0,"n")=="1");
    auto expired=token;
    CHECK(deliver_one(t.mail,6,sender)==MailResult::idle);
    t.query("UPDATE jkc_identity.recovery SET next_attempt=now()");
    transport=MailResult::unknown;
    CHECK(deliver_one(t.mail,6,sender)==MailResult::unknown);
    CHECK(delivered==3 && token!=expired);
    CHECK(deliver_one(t.mail,6,sender)==MailResult::idle);
    CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.recovery WHERE delivery='uncertain'").get(0,"n")=="1");
    t.query("UPDATE jkc_identity.recovery SET expires_at=now()-interval '1 sec'");
    verify["token"]=token;
    guest.api("POST","auth/reset",verify,401);
    t.query("UPDATE jkc_identity.recovery SET expires_at=now()+interval '1 min'");
    auto race=[&](){return guest.request("POST","auth/reset",verify.dump())->status;};
    auto other=std::async(std::launch::async,race);
    int a=race(),b=other.get();
    CHECK(std::min(a,b)==200 && std::max(a,b)==401);
    user.api("GET","auth/me",nullptr,401);
    user.token=guest.api("POST","auth/login",auth(email,password)).at("token").get<std::string>();
    user.api("POST","auth/close",{{"current_password",password},{"confirm",false}},400);
    user.api("POST","auth/close",{{"current_password",password},{"confirm",true}});
    user.api("GET","auth/me",nullptr,401);
    guest.api("POST","auth/login",auth(email,password),401);
    guest.api("POST","auth/register",auth("retry@example.invalid",password));
    transport=MailResult::offline;
    for(int i=0;i<3;++i) {
        t.query("UPDATE jkc_identity.enrollment SET next_attempt=now()");
        CHECK(deliver_one(t.mail,6,sender)==MailResult::offline);
    }
    CHECK(deliver_one(t.mail,6,sender)==MailResult::exhausted);
    CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.enrollment WHERE digest IS NULL AND delivery='rejected' AND attempts=3").get(0,"n")=="1");
    CHECK(guest.api("GET","auth/capabilities").at("registration")==false);
    CHECK(delivered==6);
    t.query("UPDATE jkc_identity.mail_allowance SET daily_attempts=50");
    CHECK(deliver_one(t.mail,50,sender)==MailResult::exhausted);
    CHECK(t.query("SELECT sum(attempts) AS n FROM jkc_identity.mail_budget").get(0,"n")=="10");
    // There is just one approved attempt left. Independent handlers share
    // the same transaction barrier and cannot both draw down that attempt.
    t.query("UPDATE jkc_identity.mail_allowance SET total_attempts=11");
    t.query("INSERT INTO jkc_identity.enrollment(email) VALUES('quota1@example.invalid'),('quota2@example.invalid')");
    std::atomic<int> remaining{0};
    auto draw=[&] {
        return deliver_one(t.mail,50,[&](const std::string&,bool,const std::string&) {
            ++remaining;
            return MailResult::accepted;
        });
    };
    auto pending=std::async(std::launch::async,draw);
    auto first=draw(),second_draw=pending.get();
    CHECK((first==MailResult::accepted && second_draw==MailResult::exhausted) ||
          (first==MailResult::exhausted && second_draw==MailResult::accepted));
    CHECK(remaining==1);
    CHECK(t.query("SELECT sum(attempts) AS n FROM jkc_identity.mail_budget").get(0,"n")=="11");
    admin.api("POST","auth/logout");
    admin.api("GET","auth/me",nullptr,401);
    CHECK(t.query("SELECT count(*) AS n FROM jkc_identity.audit").get(0,"n")=="3");
}
} // namespace

int main() {
    try {
        CHECK(env("PGUSER")=="jkc_synthetic" && env("PGHOST").starts_with("/tmp/jkc01-pg.") && env("PGPORT")=="25431");
        for(const char* k:{"JKC_IDENTITY_ADMIN_WRITE","JKC_IDENTITY_MAIL","JKC_IDENTITY_SIGNUP",
                           "JKC_IDENTITY_AVATARS","JKC_AVATAR_DIRECTORY"})unsetenv(k);
        Local instance;
        run(instance);
        std::cout<<"PASS local identity checks="<<checks<<" png="<<has_png()<<"\n";
    } catch(const DbError& e) {std::cerr<<"database "<<e.sqlstate()<<"\n";return 1;}
      catch(const std::exception& e) {std::cerr<<"test failure: "<<e.what()<<"\n";return 1;}
      catch(...) {std::cerr<<"test rejected\n";return 1;}
}
