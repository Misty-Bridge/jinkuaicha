#include "mail.hpp"
#include "jkc/origin.hpp"
#include <cstdlib>
#include "internal.hpp"
#include <openssl/crypto.h>
#include <algorithm>
#include <ctime>
#include <utility>

namespace jkc::identity {
namespace {
struct Ticket {
    std::string token=secret();
    ~Ticket() { OPENSSL_cleanse(token.data(),token.size()); }
};
constexpr auto pending_register=R"SQL(
    WITH due AS (
      SELECT e.email FROM jkc_identity.enrollment e
      WHERE e.delivery='queued' AND e.digest IS NULL AND e.attempts<3
        AND e.requested_at BETWEEN clock_timestamp()-interval '25 min' AND clock_timestamp()
        AND e.next_attempt<=clock_timestamp() AND NOT EXISTS (
           SELECT FROM jkc_identity.accounts a WHERE a.email=e.email AND a.state<>'pending')
      ORDER BY e.requested_at,e.email LIMIT 1 FOR UPDATE OF e SKIP LOCKED
    ) UPDATE jkc_identity.enrollment e SET attempts=attempts+1,
         delivery='reserved',digest=decode($1,'hex'),expires_at=clock_timestamp()+interval '20 min'
      FROM due WHERE e.email=due.email RETURNING e.email,e.attempts
)SQL";
constexpr auto pending_reset=R"SQL(
    WITH due AS (
      SELECT e.account_id,a.email FROM jkc_identity.recovery e
      JOIN jkc_identity.accounts a ON a.id=e.account_id AND a.state='active'
      WHERE e.delivery='queued' AND e.digest IS NULL AND e.attempts<3
        AND e.requested_at BETWEEN clock_timestamp()-interval '25 min' AND clock_timestamp()
        AND e.next_attempt<=clock_timestamp()
      ORDER BY e.requested_at,e.account_id LIMIT 1 FOR UPDATE OF e SKIP LOCKED
    ) UPDATE jkc_identity.recovery e SET attempts=attempts+1,
         delivery='reserved',digest=decode($1,'hex'),expires_at=clock_timestamp()+interval '20 min'
      FROM due WHERE e.account_id=due.account_id RETURNING due.email,e.attempts
)SQL";
void ready(Connection& db,bool yes) {
    if(yes)db.exec(R"(INSERT INTO jkc_identity.mail_health(singleton,observed_at)
        VALUES(true,clock_timestamp()) ON CONFLICT (singleton) DO UPDATE SET observed_at=excluded.observed_at
        WHERE jkc_identity.mail_health.observed_at<clock_timestamp()-interval '20 sec')");
    else db.exec("DELETE FROM jkc_identity.mail_health");
}
} // namespace

MailResult deliver_one(Pool& pool,int budget,const MailSender& send) {
    require(features().mail && budget>0 && budget<=200 && send,503);
    Ticket ticket;
    const auto hash=digest(ticket.token);
    bool enrollment=false;
    std::string email;
    int attempts=0;
    {
        auto db=pool.acquire();
        Transaction tx(db);
        // Never replay an uncertain delivery after a restart. Stale entries
        // expire or may be superseded by a fresh, rate-limited user request.
        // The absolute lifetime limit includes ALL reservations in this DB.
        // No counter resets on restart or on a Beijing calendar-day boundary.
        // Do not send or announce readiness from a staging/legacy recovery DB.
        // A migration uses the matching exclusive lock for each import.
        if (db.exec("SELECT pg_try_advisory_xact_lock_shared(183562,8) AS ok").get(0,"ok")!="t" ||
            !db.exec("SELECT FROM jkc_identity.import_state WHERE NOT sealed").empty())
            return MailResult::exhausted;
        db.exec("SELECT pg_advisory_xact_lock(183562,4)");
        auto approval=db.exec(R"(SELECT daily_attempts,total_attempts,
                (clock_timestamp() AT TIME ZONE 'Asia/Shanghai')::date AS today
            FROM jkc_identity.mail_allowance
            WHERE singleton AND exclusive AND valid_until>clock_timestamp()+interval '30 seconds'
              AND (clock_timestamp() AT TIME ZONE 'Asia/Shanghai')::time
                  BETWEEN time '00:00:30' AND time '23:59:29'
            FOR SHARE)");
        if(approval.empty()) {
            ready(db,false);
            tx.commit();
            return MailResult::exhausted;
        }
        budget=std::min(budget,std::stoi(approval.get(0,"daily_attempts")));
        const auto today=approval.get(0,"today");
        const auto maximum=std::stoi(approval.get(0,"total_attempts"));
        auto used=db.exec("SELECT coalesce(sum(attempts),0) AS n FROM jkc_identity.mail_budget");
        const auto total=std::stoll(used.get(0,"n"));
        if(total>=maximum) {
            ready(db,false);
            tx.commit();
            return MailResult::exhausted;
        }
        db.exec("INSERT INTO jkc_identity.mail_budget(day) VALUES($1) ON CONFLICT DO NOTHING",{today});
        auto meter=db.exec(R"(SELECT attempts FROM jkc_identity.mail_budget
                   WHERE day=$1 FOR UPDATE)",{today});
        if(std::stoi(meter.get(0,"attempts"))>=budget) {
            ready(db,false);
            tx.commit();
            return MailResult::exhausted;
        }
        auto task=db.exec(pending_reset,{hash});
        if(task.empty() && features().signup) {
            enrollment=true;
            task=db.exec(pending_register,{hash});
        }
        if(task.empty()) {
            ready(db,true);
            tx.commit();
            return MailResult::idle;
        }
        email=task.get(0,"email");
        require(normalize_email(email)==email);
        attempts=std::stoi(task.get(0,"attempts"));
        auto accounted=db.exec(R"(UPDATE jkc_identity.mail_budget SET attempts=attempts+1
              WHERE day=$1 RETURNING attempts)",{today});
        ready(db,std::stoi(accounted.get(0,"attempts"))<budget && total+1<maximum);
        tx.commit();
    }

    MailResult outcome=MailResult::unknown;
    try { outcome=send(email,enrollment,ticket.token); }
    catch(...) { /* Never echo a provider exception or proof. */ }
    const auto status=outcome==MailResult::accepted?"accepted":
        outcome==MailResult::offline && attempts<3?"queued":
        outcome==MailResult::offline || outcome==MailResult::rejected?"rejected":"uncertain";
    auto db=pool.acquire();
    Transaction tx(db);
    // A verification or password rotation may have removed this row while the
    // transport was outside the transaction. Match only the exact reservation.
    std::string table=enrollment?"enrollment":"recovery";
    db.exec("UPDATE jkc_identity."+table+R"SQL( SET delivery=$2,
        digest=CASE WHEN $2 IN ('queued','rejected') THEN NULL ELSE digest END,
        expires_at=CASE WHEN $2 IN ('queued','rejected') THEN NULL ELSE expires_at END,
        next_attempt=clock_timestamp() + attempts*interval '90 seconds'
        WHERE digest=decode($1,'hex') AND delivery='reserved')SQL",{hash,status});
    if(outcome!=MailResult::accepted) ready(db,false);
    tx.commit();
    return outcome;
}

std::string verification_message(const std::string& from,const std::string& to,
                                 bool verify,const std::string& token) {
    require(normalize_email(from)==from && normalize_email(to)==to && token_shape(token));
    std::time_t now=std::time(nullptr);
    std::tm tm{};
    char date[64]{};
    require(gmtime_r(&now,&tm) && std::strftime(date,sizeof date,"%a, %d %b %Y %H:%M:%S +0000",&tm),503);
    std::string out="Date: "+std::string(date)+"\r\nFrom: JinKuaiCha <"+from+">\r\nTo: <"+to+">\r\n";
    out+=verify?"Subject: JinKuaiCha - Confirm your email\r\n":"Subject: JinKuaiCha - Reset your password\r\n";
    out+="MIME-Version: 1.0\r\nContent-Type: text/plain; charset=UTF-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n";
    out+=verify?"请打开下方链接，验证邮箱并设置金快查登录密码。\r\n":
                "请打开下方链接，重置金快查登录密码。\r\n";
    const auto* origin=std::getenv("JKC_MAIL_PUBLIC_ORIGIN");
    require(origin && jkc::https_origin(origin),503);
    out+="\r\n"+std::string(origin)+"/classic#";
    out+=verify?"verify=":"reset=";
    out+=token;
    out+="\r\n\r\n链接 20 分钟内有效，仅能使用一次。若你没有发起此操作，请忽略本邮件。\r\n";
    return out;
}
} // namespace jkc::identity
