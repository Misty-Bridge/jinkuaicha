#include "modules.hpp"
#include <hiredis/hiredis.h>
#include <cstdlib>
#include <sys/stat.h>
#include <sys/un.h>

namespace jkc::api {
namespace {
bool redis_ping() {
    const auto* path=std::getenv("JKC_REDIS_SOCKET");
    struct stat type{};
    if (!path || path[0]!='/' || std::string_view(path).size()>=sizeof(sockaddr_un::sun_path) ||
        lstat(path,&type)!=0 || !S_ISSOCK(type.st_mode)) return false;
    const timeval timeout{0,250000};
    std::unique_ptr<redisContext,decltype(&redisFree)> db(redisConnectUnixWithTimeout(path,timeout),redisFree);
    if (!db || db->err || redisSetTimeout(db.get(),timeout)!=REDIS_OK) return false;
    std::unique_ptr<redisReply,decltype(&freeReplyObject)> reply(
        static_cast<redisReply*>(redisCommand(db.get(),"PING")),freeReplyObject);
    return reply && reply->type==REDIS_REPLY_STATUS && reply->str &&
           std::string_view(reply->str,reply->len)=="PONG";
}

Json database(Pool& pool) {
    auto db=pool.acquire();
    return one(db.exec(R"SQL(
        SELECT jsonb_build_object('connections',count(*),
             'idle',count(*) FILTER(WHERE state='idle'),
             'in_recovery',pg_is_in_recovery()) AS item
        FROM pg_stat_activity WHERE datname=current_database() AND usename=current_user
    )SQL"));
}

Json queue(Pool& pool) {
    auto db=pool.acquire();
    return one(db.exec(R"SQL(
        SELECT jsonb_build_object(
          'ready',count(*) FILTER(WHERE state IN ('ready','retry') AND due_at<=now()),
          'running',count(*) FILTER(WHERE state='running'),
          'stale_leases',count(*) FILTER(WHERE state='running' AND lease_until<now()),
          'overdue',count(*) FILTER(WHERE state IN ('ready','retry','running') AND deadline<now()),
          'last_activity',max(updated_at)) AS item FROM jkc_ingest_job
          WHERE state IN ('ready','retry','running') OR day>=current_date-1
    )SQL"));
}

Json fetcher(Pool& pool) {
    auto db=pool.acquire();
    return rows(db.exec(R"SQL(
        SELECT jsonb_build_object(
          'kind',kind,'total',count(*),
          'complete',count(*) FILTER(WHERE state IN ('complete','confirmed')),
          'attention',count(*) FILTER(WHERE state IN ('failed','manual','expired','partial')),
          'updated_at',max(updated_at)) AS item
        FROM jkc_ingest_job WHERE day BETWEEN current_date-1 AND current_date
        GROUP BY kind ORDER BY kind
    )SQL"));
}

Json health(const Features& f) {
    Json result={{"database","ok"},{"market",database(f->market->pool())},
                 {"identity",database(f->identity)},{"modules",database(f->store)},
                 {"outbound",false},{"redis",redis_ping()?"ok":"unavailable"}};
    try {result["queue"]=queue(f->market->pool());}
    catch (const DbError&) {result["queue"]="unavailable";}
    result["evaluation"]={{"enabled",f->evaluate},{"scans",f->detector->scans.load()},
        {"failures",f->detector->failures.load()},{"recorded",f->detector->recorded.load()},
        {"invalid",f->detector->invalid.load()},{"last_ok",f->detector->last_ok.load()}};
    return result;
}

Json diagnose(const Features& f,const Request& req) {
    const auto kind=req.matches[1].str();
    if (kind=="db") return health(f);
    if (kind=="queue") return queue(f->market->pool());
    if (kind=="fetcher") return fetcher(f->market->pool());
    if (kind=="redis") {
        if (!redis_ping()) throw Error(503,"未启用本机缓存诊断，或缓存不可用");
        return {{"redis","ok"}};
    }
    auto code=query(req,"code");
    if (!fund_code(code)) throw Error(422,"基金代码无效");
    auto board=f->market->snapshot();
    const auto& fund=board->find(code).data;
    return {{"code",code},{"trade_date",field(fund,"trade_date")},{"price_date",field(fund,"price_date")},
            {"has_nav",positive(field(fund,"nav"))},{"has_price",positive(field(fund,"price"))},
            {"is_stale",field(fund,"is_stale")},{"is_suspended",field(fund,"is_suspended")}};
}

void audit(Connection& db,const std::string& actor,const std::string& action,const char* status) {
    db.exec("INSERT INTO jkc_modules.admin_audit(actor_id,action,result) VALUES($1,$2,$3)",{actor,action,status});
}

void operate(const Features& f,const Request& req,Response& res) {
    const auto user=require_principal(req,&f->identity,true);
    const auto action=req.matches[1].str();
    const bool cache=action=="cache-clear";
    if (!req.body.empty() && !read_object(req,512).empty()) throw Error(422,"此操作不接受参数");
    if (!req.params.empty() && (!cache || req.params.size()!=1 || query(req,"pattern")!="*"))
        throw Error(422,"仅允许清理本进程公开行情缓存");
    const bool enabled=cache?(f->serves_public && f->cache_clear):(f->refresh && f->maintenance);
    auto db=f->store.acquire();
    audit(db,user.id,action,enabled?"requested":"disabled");
    if (!enabled) throw Error(503,"此操作未启用");
    try {
        if (cache) {
            f->market->invalidate();
        } else {
            auto maintenance=f->maintenance->acquire();
            Transaction tx(maintenance);
            // Keep tighter role/connection ceilings during administrative work.
            maintenance.exec(R"SQL(
                SELECT pg_catalog.set_config(s.name,cap.ms::text,true)
                FROM pg_catalog.pg_settings s
                JOIN (VALUES ('lock_timeout',1000),('statement_timeout',10000)) cap(name,ms)
                  ON s.name=cap.name AND s.unit='ms'
                WHERE s.setting::integer=0 OR s.setting::integer>cap.ms
            )SQL");
            maintenance.exec("REFRESH MATERIALIZED VIEW CONCURRENTLY public.fund_snapshot");
            tx.commit();
        }
    } catch (...) {
        audit(db,user.id,action,"failed");
        throw Error(503,"操作依赖不可用或执行失败");
    }
    audit(db,user.id,action,"completed");
    if (cache) ok(res,{{"cleared",true},{"scope","local_public_market"}});
    else ok(res,{{"refreshed",true}});
}
} // namespace

void register_admin(Server& server,const Features& f) {
    server.Get("/api/v1/diagnostics",[f](const Request& req,Response& res) {
        require_principal(req,&f->identity,true);
        ok(res,health(f));
    });
    server.Get("/api/v1/admin/monitor",[f](const Request& req,Response& res) {
        require_principal(req,&f->identity,true);
        auto result=health(f);
        result["database"]=result.at("market");
        ok(res,result);
    });
    server.Get(R"(/api/v1/admin/diagnose/(redis|db|fetcher|queue|fund))",
        [f](const Request& req,Response& res) {
            require_principal(req,&f->identity,true);
            ok(res,diagnose(f,req));
        });
    server.Get("/api/v1/admin/audit-log",[f](const Request& req,Response& res) {
        require_principal(req,&f->identity,true);
        auto limit=integer(req,"limit",50,1,500);
        auto db=f->store.acquire();
        ok(res,rows(db.exec(R"SQL(
            SELECT jsonb_build_object('id',id,'action',action,'status',result,'created_at',created_at) AS item
            FROM jkc_modules.admin_audit ORDER BY id DESC LIMIT $1
        )SQL",{std::to_string(limit)})));
    });
    server.Post(R"(/api/v1/admin/ops/(cache-clear|mv-refresh))",
        [f](const Request& req,Response& res){operate(f,req,res);});
}
} // namespace jkc::api
