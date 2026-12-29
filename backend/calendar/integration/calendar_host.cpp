#include "calendar_host.hpp"
#include <memory>

namespace jkc::ingest {
namespace {
using namespace std::chrono_literals;
using jkc::calendar::require;

// No privileged session reuse. One short market transaction guards a separate
// calendar transaction. Never keep a feed slot or either connection during HTTP.
class MaintenanceLease {
    Context& ctx;
    const Job& job;
    Connection market;
    Transaction tx;
public:
    MaintenanceLease(Context& c,const Job& j,Connection& publisher)
        :ctx(c),job(j),market(c.pool.acquire(150ms)),tx(market) {
        require(publisher.in_transaction() && !j.writer_epoch.empty() && j.kind=="maintenance",
                "calendar_actor");
        limit_waits(market,650,150);
        writer_fence(market,j.writer_epoch,j.archive_enabled);
        // The feed lock and the publisher lock must be on the SAME database.
        // A misconfigured calendar database must not receive even a probe.
        auto pid=market.exec("SELECT pg_backend_pid() AS pid").get(0,"pid");
        auto shared=publisher.exec(R"(
            SELECT pg_try_advisory_xact_lock_shared(1246446381,4) AS held
             WHERE EXISTS(
                SELECT FROM pg_catalog.pg_locks WHERE locktype='advisory' AND granted
                AND database=(SELECT oid FROM pg_catalog.pg_database WHERE datname=current_database())
                AND classid=1246446381 AND objid=4 AND objsubid=2 AND mode='ShareLock' AND pid=$1::int
            )
        )",{pid});
        require(shared.size()==1 && shared.get(0,"held")=="t","calendar_actor");
        verify();
    }
    void verify() {
        const auto t=ctx.now();
        require(!ctx.stopping() && ctx.may_receive() && day_of(t)==job.day && t>=job.due && t<job.deadline,"calendar_actor");
        writer_fence(market,job.writer_epoch,job.archive_enabled);
        auto r=market.exec(R"(
            SELECT id,floor(extract(epoch FROM lease_until))::bigint AS lease_end FROM public.jkc_ingest_job
            WHERE id=$1 AND attempt=$2 AND kind='maintenance' AND day=$3::date AND slot=$4
              AND state='running' AND lease_until>to_timestamp($5::bigint)
              AND due_at=to_timestamp($6::bigint) AND deadline=to_timestamp($7::bigint)
            FOR UPDATE
        )",{std::to_string(job.id),std::to_string(job.attempt),job.day,std::to_string(job.slot),
            std::to_string(t),std::to_string(job.due),std::to_string(job.deadline)});
        require(r.size()==1,"calendar_actor");
        // FOR UPDATE can have waited for a row. Check the owner again
        // with a fresh READ COMMITTED statement after that wait.
        writer_fence(market,job.writer_epoch,job.archive_enabled);
        auto checked=ctx.now();
        require(!ctx.stopping() && ctx.may_receive() && checked>=t &&
                checked<job.deadline && checked<std::stoll(r.get(0,"lease_end")) && day_of(checked)==job.day,"calendar_actor");
    }
    // No market mutation. Releasing this read lock requires no durable receipt.
};
}
jkc::calendar::Guard calendar_guard(Context& ctx,const Job& job) {
    return [&ctx,&job](Connection& publisher)->jkc::calendar::Verification {
        try {
            auto lease=std::make_shared<MaintenanceLease>(ctx,job,publisher);
            return [lease] {
                try {lease->verify();}
                catch (...) {throw std::runtime_error("calendar_actor");}
            };
        } catch (...) {throw std::runtime_error("calendar_actor");}
    };
}
bool check_exchange_calendar(Context& ctx,const Job& job,Json& receipt) {
    try {
        const auto result=jkc::calendar::configured_cycle(calendar_guard(ctx,job));
        if (result.at("state")=="disabled")return true;
        int registered=0,inserted=0;
        for (const auto& year:result.at("years")) {
            registered+=year.value("registered",0);
            inserted+=year.value("inserted",0);
        }
        receipt["calendar_sync"]=result;
        receipt["calendar_registered"]=registered;
        receipt["calendar_inserted"]=inserted;
        receipt["calendar_sync_failed"]=result.at("failures");
        return result.at("state")=="ready";
    } catch(const std::exception&) {
        receipt["calendar_sync"]={{"state","warning"},{"reason","calendar_unavailable"}};
        receipt["calendar_sync_failed"]=1;
        return false;
    }
}
} // namespace jkc::ingest
