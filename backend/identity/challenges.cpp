#include "internal.hpp"

namespace jkc::identity {
namespace {
using Request=httplib::Request;
using Response=httplib::Response;
bool mail_ready(Pool& pool) {
    if(!features().mail) return false;
    auto db=pool.acquire();
    return !db.exec(R"(SELECT 1 FROM jkc_identity.mail_health WHERE singleton
         AND observed_at BETWEEN clock_timestamp()-interval '75 seconds' AND clock_timestamp())").empty();
}
void capabilities(const Request&,Response& res,Pool& pool) {
    const auto flags=features();
    const bool live=mail_ready(pool);
    ok(res,{{"mode","accounts"},{"registration",live&&flags.signup},{"recovery",live},
            {"avatars",flags.avatars},{"management",flags.admin},{"rules",false}});
}
void start_signup(const Request& req,Response& res,Pool& pool) {
    require(features().signup,403);
    require(mail_ready(pool),503);
    auto data=body(req,{"email","password"});
    auto email=normalize_email(str(data,"email"));
    // Never activate the password from the unsigned request. Only the holder
    // of the verification link can set a password and confirm this address.
    check_new_password(str(data,"password"));
    throttle(pool,"signup",email,4);
    auto db=pool.acquire();
    db.exec(R"(INSERT INTO jkc_identity.enrollment AS q(email)
        SELECT $1::text WHERE NOT EXISTS (SELECT 1 FROM jkc_identity.accounts WHERE email=$1 AND state<>'pending')
        ON CONFLICT(email) DO UPDATE SET requested_at=now(),digest=NULL,expires_at=NULL,attempts=0,next_attempt=now(),delivery='queued'
        WHERE q.requested_at<now()-interval '30 min'
        OR (q.expires_at IS NOT NULL AND q.expires_at<now() AND q.requested_at<now()-interval '1 min'))",{email});
    ok(res,{{"accepted",true},{"delivery","queued_or_ignored"},{"verification_required",true}});
}
void recover(const Request& req,Response& res,Pool& pool) {
    require(mail_ready(pool),503);
    auto email=normalize_email(str(body(req,{"email"}),"email"));
    throttle(pool,"recover",email,4);
    auto db=pool.acquire();
    db.exec(R"(INSERT INTO jkc_identity.recovery AS q(account_id)
        SELECT id FROM jkc_identity.accounts WHERE email=$1 AND state='active'
        ON CONFLICT(account_id) DO UPDATE SET requested_at=now(),digest=NULL,expires_at=NULL,attempts=0,next_attempt=now(),delivery='queued'
        WHERE q.requested_at<now()-interval '30 min'
        OR (q.expires_at IS NOT NULL AND q.expires_at<now() AND q.requested_at<now()-interval '1 min'))",{email});
    ok(res,{{"accepted",true},{"delivery","queued_or_ignored"}});
}
void complete(const Request& req,Response& res,Pool& pool,bool enroll) {
    if(enroll) require(features().signup,403);
    require(features().mail,503);
    auto data=body(req,{"token","password"});
    auto raw=str(data,"token");
    require(token_shape(raw),401);
    auto key=digest(raw);
    {
        auto db=pool.acquire();
        auto known=db.exec(enroll?
            "SELECT 1 FROM jkc_identity.enrollment WHERE digest=decode($1,'hex') AND expires_at>clock_timestamp()":
            "SELECT 1 FROM jkc_identity.recovery WHERE digest=decode($1,'hex') AND expires_at>clock_timestamp()",{key});
        require(!known.empty(),401);
    }
    auto changed=new_hash(str(data,"password"));
    auto db=pool.acquire();
    Transaction tx(db);
    if(enroll) {
        auto q=db.exec(R"(DELETE FROM jkc_identity.enrollment
             WHERE digest=decode($1,'hex') AND expires_at>clock_timestamp() RETURNING email)",{key});
        require(!q.empty(),401);
        auto a=db.exec(R"(INSERT INTO jkc_identity.accounts AS old(id,email,password_hash,state)
          VALUES(gen_random_uuid(),$1,$2,'active')
          ON CONFLICT(email) DO UPDATE SET password_hash=excluded.password_hash,state='active'
          WHERE old.state='pending' AND old.role='user' AND old.password_hash IS NULL
            AND NOT EXISTS(SELECT 1 FROM jkc_identity.account_closures WHERE account_id=old.id)
          RETURNING id)",{q.get(0,"email"),changed});
        require(!a.empty(),401);
        revoke(db,a.get(0,"id"));
    } else {
        // Lock the account before consuming the one-use receipt. A password
        // change, ban or second reset that wins this race invalidates our receipt.
        auto a=db.exec(R"(SELECT a.id FROM jkc_identity.accounts a JOIN jkc_identity.recovery r
          ON r.account_id=a.id WHERE r.digest=decode($1,'hex') AND r.expires_at>clock_timestamp()
          AND a.state='active' FOR UPDATE OF a)",{key});
        require(!a.empty(),401);
        auto id=a.get(0,"id");
        require(db.exec(R"(DELETE FROM jkc_identity.recovery WHERE account_id=$1
            AND digest=decode($2,'hex') AND expires_at>clock_timestamp())",{id,key}).affected()==1,401);
        db.exec("UPDATE jkc_identity.accounts SET password_hash=$2 WHERE id=$1",{id,changed});
        revoke(db,id);
    }
    tx.commit();
    ok(res,{{enroll?"verified":"reset",true}});
}
} // namespace
void add_challenges(httplib::Server& server, Pool& pool) {
    server.Get("/api/v1/auth/capabilities",guard(pool,capabilities));
    server.Post("/api/v1/auth/register",guard(pool,start_signup));
    server.Post("/api/v1/auth/recover",guard(pool,recover));
    server.Post("/api/v1/auth/verify",guard(pool,[](const Request& req,Response& res,Pool& p){complete(req,res,p,true);}));
    server.Post("/api/v1/auth/reset",guard(pool,[](const Request& req,Response& res,Pool& p){complete(req,res,p,false);}));
}
} // namespace jkc::identity
