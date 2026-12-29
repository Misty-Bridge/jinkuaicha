// Exercise the optional daily maintenance connector in an isolated PG sandbox.
#include "calendar_host.hpp"
#include "jkc/ingest/worker.hpp"
#include <cstdlib>
#include <iostream>
using namespace jkc::ingest;
using namespace jkc::calendar;
using std::string;
namespace {
struct NoFeeds final: Source {
    string get(Feed,std::string_view,int) override {throw std::runtime_error("unexpected_http");}
    void pause(int) override {throw std::runtime_error("unexpected_pause");}
};
template<typename F>void actor_rejected(F fn) {
    try {fn();}
    catch(const std::runtime_error& e) {
        require(std::string_view(e.what())=="calendar_actor","wrong_rejection");return;
    }
    throw std::runtime_error("expected_rejection");
}
}
int main(int argc,char**argv) {
    try {
        require(argc==3,"host_args");
        string home=argv[1];
        require(home.starts_with("/tmp/jkc-qa-") && home.find('/',5)==home.npos &&
                home.find_first_not_of("_-/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==home.npos,
                "private_socket");
        auto base=std::filesystem::path(argv[2]);
        auto pg="host="+home+" port=25436 connect_timeout=2 dbname=postgres user=";
        jkc::Pool market(pg+"qa_worker",2),publisher(pg+"qa_calendar",1),
                  wrong("host="+home+" port=25436 connect_timeout=2 dbname=other user=qa_calendar",1);
        validate_writer(market,false);
        auto epoch=enter_writer(market);
        Job job;
        for (auto& p:plan_day("2026-12-30",true))if(p.kind=="maintenance")static_cast<Plan&>(job)=p;
        require(job.slot==at(8,10),"maintenance_slot");
        job.archive_enabled=false;job.writer_epoch=epoch;job.id=1;job.attempt=1;
        Second current=job.due+1;
        bool stop=false;
        NoFeeds deny;
        Context ctx{market,deny,[&]{return current;},[&]{return stop;}};
        auto gate=calendar_guard(ctx,job);
        auto pins=canonical(read_bytes(base/"verified/calendar/pins.json",4096));
        Millis simulated=1798571245000LL;
        auto source=[&](int year){
           return replay(base/"verified",base/"evidence",year,pins.at("versions").at(std::to_string(year)),simulated);
        };
        auto old=source(2026);
        auto fresh=source(2027);
        auto installed=inspect(publisher,old,simulated,true,gate);
        require(installed.at("ready")==true && installed.at("inserted")==0,"existing_year");
        auto count=[&]{
            auto db=publisher.acquire();
            return std::stoi(db.exec("SELECT count(*) n FROM public.trade_calendar").get(0,"n"));
        };
        require(count()==365,"prior_count");
        actor_rejected([&]{auto c=wrong.acquire();jkc::Transaction tx(c);gate(c);});
        ++job.attempt;
        actor_rejected([&]{inspect(publisher,fresh,simulated,true,gate);});
        --job.attempt;stop=true;
        actor_rejected([&]{inspect(publisher,fresh,simulated,true,gate);});
        stop=false;
        ctx.may_receive=[]{return false;};
        actor_rejected([&]{inspect(publisher,fresh,simulated,true,gate);});
        ctx.may_receive=[]{return true;};
        const auto original=job.writer_epoch;
        job.writer_epoch="999999999";
        actor_rejected([&]{inspect(publisher,fresh,simulated,true,gate);});
        job.writer_epoch=original;
        require(count()==365,"unexpected_write");
        // Expiry *after* the candidate rows and provenance were written.
        actor_rejected([&]{
            inspect(publisher,fresh,simulated,true,[&](jkc::Connection& c) {
                auto check=gate(c);
                return [&,check]{current=job.due+181;check();};
            });
        });
        require(count()==365,"late_lease");
        current=job.due+1;
        int calls=0;
        auto stats=cycle(publisher,home,[&](int year,bool sh) {
            require(year==2027 && ++calls<=2,"unexpected_probe");
            // No feed connection held during either receive.
            auto db=market.acquire(std::chrono::milliseconds{150});
            db.exec("SELECT 1");
            if (sh)current=job.due+181;
            auto sample=sh?fresh.sh:fresh.sz;
            sample.fetched_ms=simulated;
            return sample;
        },[&]{return simulated;},gate);
        require(calls==1 && stats.at("failures")==1 &&
             stats.at("years")[1].at("reason")=="calendar_actor" && count()==365,"late_download");
        current=job.due+1;
        auto applied=inspect(publisher,fresh,simulated,true,gate);
        require(applied.at("inserted")==365 && count()==730,"atomic_apply");
        auto ordinary=run_maintenance(ctx,job);
        require(!ordinary.counts.contains("calendar_sync"),"disabled_changed");
        setenv("JKC_CALENDAR_SYNC_ENABLED","1",1);
        auto missing=run_maintenance(ctx,job);
        require(missing.state=="partial" && missing.counts.at("calendar_sync_failed")==1,"missing_config");
        setenv("JKC_CALENDAR_DATABASE_URL",(pg+"qa_calendar").c_str(),1);
        setenv("JKC_CALENDAR_ROOT",home.c_str(),1);
        // Use the real entry point only when its current year is represented.
        // Other dates use injected time and the same gate, with zero transport.
        const auto real=clock_ms();
        if(local_day(real)>=as_day(2026,12) && local_day(real)<as_day(2027)) {
            auto res=run_maintenance(ctx,job);
            require(res.counts.at("calendar_sync_failed")==0 &&
                    res.counts.at("calendar_registered")==0 && res.counts.at("calendar_inserted")==0,
                    "maintenance_sync");
        }
        auto final=cycle(publisher,home,[&](int,bool)->Raw {
            ++calls;throw std::runtime_error("unexpected_http");
        },[&]{return simulated;},gate);
        require(final.at("state")=="ready" && calls==1,"restore_without_network");
        std::cout<<"PASS private host gate wrong_database=1 wrong_owner=1 cancelled=1 wrong_attempt=1 "
                   "expired_precommit=1 expired_during_fetch=1 second_request=0 receive_hold=1 inserted=365 repeat_fetch=0\n";
    } catch(const jkc::DbError& e) {
        std::cerr<<"host SQLSTATE "<<e.sqlstate()<<"\n";return 1;
    } catch(const std::exception& e) {
        std::cerr<<"host check failed "<<e.what()<<"\n";return 1;
    }
}
