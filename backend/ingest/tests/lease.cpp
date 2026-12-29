// Two independent sessions against a throwaway UNIX-socket-only PG14.
// The pause does not rely on wall-clock scheduling: a real PostgreSQL lock
// blocks the archive planner, and an injected Beijing clock expires its lease.
#include "jkc/ingest/source.hpp"
#include <atomic>
#include <future>
#include <iostream>
#include <thread>

using namespace jkc;
using namespace jkc::ingest;
namespace {
struct Offline final : Source {
    std::string get(Feed,std::string_view,int) override { throw FeedError("unexpected_source"); }
    void pause(int) override {}
};
void check(bool ok,const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void seed(Pool& pool) {
    auto db=pool.acquire();
    db.exec("INSERT INTO trade_calendar SELECT d::date,extract(isodow FROM d)<=5 "
            "FROM generate_series(date '2024-12-09',date '2024-12-25','1 day') d");
    db.exec("INSERT INTO fund_category VALUES('510025','ETF'),('160025','LOF')");
    db.exec("INSERT INTO fund_info(code,name,market) VALUES('510025','Test ETF','SH'),('160025','Test LOF','SZ')");
    for(auto day:{"2024-12-20","2024-12-23","2024-12-24"})
        db.exec("INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav,nav_date,nav_source,data_source) "
                "SELECT code,$1::date,1.02,100,10200,1,$1::date,'lsjz','tencent_kline' FROM fund_category",{day});
    db.exec("INSERT INTO jkc_ingest_roster(day,code,category) SELECT d::date,code,category FROM fund_category "
            "CROSS JOIN generate_series(date '2024-12-23',date '2024-12-24','1 day') d");
    db.exec("INSERT INTO jkc_archive_authority(first_day,last_day) VALUES('2024-12-23','2024-12-24')");
}
void experiment(Pool& pool,Pool& setup) {
    seed(setup);
    Queue queue(pool);
    std::atomic<Second> now=midnight("2024-12-24")+at(8,30);
    Offline offline;
    Context ctx{pool,offline,[&]{return now.load();}};
    queue.seed(now);
    auto old=queue.claim("archive",now);
    check(old && old->day=="2024-12-23","initial claim");
    auto db=setup.acquire();
    Transaction gate(db);
    db.exec("LOCK TABLE jkc_archive_revision IN ACCESS EXCLUSIVE MODE");
    auto a=std::async(std::launch::async,[&]{
        try { run_archive(ctx,*old);return false; } catch (const std::exception&) {return true;}
    });
    bool blocked=false;
    for (int i=0;i<250 && !blocked;++i) {
        blocked=!db.exec("SELECT FROM pg_locks WHERE relation='jkc_archive_revision'::regclass "
                         "AND NOT granted AND pid<>pg_backend_pid()").empty();
        if (!blocked) std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
    now+=301;
    auto claimant=queue.claim("archive",now);
    gate.commit();
    auto rejected=a.get();
    check(blocked && rejected,"old execution paused and rejected");
    auto tally=[&](std::string day) {
        auto rows=db.exec("SELECT (SELECT count(*) FROM jkc_archive_revision WHERE trade_date=$1) revisions,"
                          "(SELECT count(*) FROM fund_daily WHERE trade_date=$1 AND fetch_batch_id IS NOT NULL) writes",
                          {day});
        return std::pair{std::stoi(rows.get(0,"revisions")),std::stoi(rows.get(0,"writes"))};
    };
    auto [revisions,writes]=tally(old->day);
    std::cout<<"expired_after_heartbeat claim_before_release="<<bool(claimant)
             <<" old_rejected="<<rejected<<" revisions="<<revisions<<" writes="<<writes<<"\n";
    if (!claimant) claimant=queue.claim("archive",now);
    check(claimant && claimant->attempt==2,"reclaim after expired attempt");
    bool stale=false;
    try {run_archive(ctx,*old);} catch(const std::exception&) {stale=true;}
    check(stale && tally(old->day)==std::pair{0,0},"reclaimed token cannot write");
    // A failure acknowledging the attempt is physically after the revision
    // INSERT. No part of that failed business transaction may survive.
    db.exec(R"(
        CREATE FUNCTION interrupt_ack() RETURNS trigger LANGUAGE plpgsql AS $$
        BEGIN
          IF NEW.state='complete' AND EXISTS(SELECT FROM jkc_archive_revision WHERE trade_date='2024-12-23')
          THEN RAISE EXCEPTION 'synthetic interrupt'; END IF;
          RETURN NEW;
        END $$
    )");
    db.exec("CREATE TRIGGER cut BEFORE UPDATE ON jkc_ingest_attempt FOR EACH ROW EXECUTE FUNCTION interrupt_ack()");
    bool aborted=false;
    try {run_archive(ctx,*claimant);} catch(const DbError& e) {aborted=e.sqlstate()=="P0001";}
    db.exec("DROP TRIGGER cut ON jkc_ingest_attempt");
    check(aborted && tally(old->day)==std::pair{0,0},"interrupt rolls back revision and daily rows");
    check(db.exec("SELECT FROM jkc_ingest_job WHERE day='2024-12-23' AND kind='archive' AND state='running' AND attempt=2").size()==1,
        "interrupted claim remains recoverable");
    now+=301;
    auto last=queue.claim("archive",now);
    check(last && last->attempt==3,"interrupt reclaims once");
    auto accepted=run_archive(ctx,*last);
    check(accepted.state=="complete" && accepted.finalized && tally(old->day)==std::pair{1,2},"new owner completes");
    std::cout<<"cut_at_receipt revisions_before_restart=0 writes_before_restart=0 revisions_after=1 writes_after=2\n";
    now=midnight("2024-12-25")+at(8,30);
    queue.seed(now);
    auto j=queue.claim("archive",now);
    check(j && j->day=="2024-12-24","second dispatch");
    db.exec("DELETE FROM trade_calendar WHERE trade_date='2024-12-22'");
    bool gap=false;
    try {run_archive(ctx,*j);}
    catch(const FeedError& e) {gap=std::string_view(e.what())=="calendar_gap";}
    check(gap && tally(j->day)==std::pair{0,0},"incomplete calendar rolls back the entire revision");
    check(db.exec("SELECT FROM jkc_ingest_attempt WHERE job_id=$1 AND state='running'",
                 {std::to_string(j->id)}).size()==1,"calendar failure does not acknowledge");
    db.exec("INSERT INTO trade_calendar VALUES('2024-12-22',false)");
    std::cout<<"calendar_hole revisions=0 writes=0 acknowledgements=0\n";
    auto receipt=run_archive(ctx,*j);
    check(receipt.state=="complete" && receipt.finalized,"archive result");
    // Crash immediately after COMMIT: there must be no second acknowledgement to send.
    now+=301;
    Queue restarted(pool);
    auto replay=restarted.claim("archive",now);
    if (replay) {
        auto result=run_archive(ctx,*replay);
        if (!result.finalized) restarted.finish(*replay,now,result);
    }
    auto [second,second_writes]=tally(j->day);
    std::cout<<"restart_before_ack claimed="<<bool(replay)<<" revisions="<<second<<" writes="<<second_writes<<"\n";
    check(revisions==0 && writes==0 && second==1 && second_writes==2 && !replay,"archive fencing");
}
}
int main(int argc,char** argv) {
    try {
        if (argc!=2 || !std::string_view(argv[1]).starts_with("/tmp/ingest-pg-") ||
            std::string_view(argv[1]).find_first_not_of("/-abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")!=std::string_view::npos)
            throw std::runtime_error("private synthetic database required");
        Pool pool("host="+std::string(argv[1])+" port=25434 user=test_ingest dbname=test_lease",4);
        Pool setup("host="+std::string(argv[1])+" port=25434 user=test_fixture dbname=test_lease",1);
        experiment(pool,setup);
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<"FAILED: "<<e.what()<<'\n';return 1;
    }
}
