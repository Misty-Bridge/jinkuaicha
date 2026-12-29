// Disposable socket-only PG14. Only the fixture role injects blocking and
// connection loss. Each code path under test uses the packaged restricted grants.
#include "jkc/ingest/worker.hpp"
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <thread>

using namespace jkc;
using namespace jkc::ingest;
using namespace std::chrono_literals;
namespace {
using std::string;
using View=std::string_view;
const string day="2024-12-24";
const Second first=midnight(day)+at(15,0,20);

void check(bool b,const char* what) {if (!b) throw std::runtime_error(what);}
template<class Check> void until(Check f,std::chrono::milliseconds wait,const char* what) {
    const auto end=std::chrono::steady_clock::now()+wait;
    while (!f()) {
        if (std::chrono::steady_clock::now()>=end) throw std::runtime_error(what);
        std::this_thread::sleep_for(10ms);
    }
}

struct Quotes final : Source {
    std::atomic<int> hits=0;
    std::atomic<bool> hold=false;
    string price="1.112";
    string get(Feed feed,View symbols,int) override {
        if (feed!=Feed::quote) throw FeedError("unexpected");
        ++hits;
        until([&]{return !hold;},12s,"mock wire timeout");
        string body;
        for(auto sym:split(symbols,',')) {
            std::vector<string> fields(50);
            fields[1]="sample";fields[2]=sym.substr(2);fields[3]=price;fields[4]="1.100";fields[5]="1.100";
            fields[6]="100";fields[30]="20241224150019";fields[32]="1.09";fields[37]="1.112";
            body+="v_"+string(sym)+"=\"";
            for (std::size_t n=0;n<fields.size();++n) body+=(n?"~":"")+fields[n];
            body+="\";\n";
        }
        return body;
    }
    void pause(int) override {}
};
struct Watch {
    std::atomic<bool> complete=false,lost=false;
    std::atomic<int> busy=0,unknown=0;
    void run(Pool& pool,Quotes& provider,const string& epoch,std::atomic<Second>& clock) {
        auto stop=std::chrono::steady_clock::now()+18s;
        Context ctx{pool,provider,[&]{return clock.load();},
            [&]{return complete || std::chrono::steady_clock::now()>=stop;}};
        supervise(ctx,[&](const Json& e) {
            auto stage=e.value("stage","");
            if (stage=="writer_lost") lost=true;
            if (stage=="pool_busy") ++busy;
            if (stage=="writer_unknown") ++unknown;
            if (e.value("state","")=="complete" && e.value("kind","")=="realtime") complete=true;
        },epoch,false);
    }
};
void seed(Connection& fixture) {
    fixture.exec("INSERT INTO trade_calendar SELECT d::date,extract(isodow FROM d)<=5 "
        "FROM generate_series('2024-12-05'::date,'2024-12-26'::date,'1 day') d");
    fixture.exec("INSERT INTO fund_category VALUES('510025','ETF'),('160025','LOF')");
    fixture.exec("INSERT INTO fund_info(code,name,market) VALUES('510025','A','SH'),('160025','B','SZ')");
    fixture.exec("INSERT INTO fund_daily(code,trade_date,close,volume,data_source) "
                 "SELECT code,'2024-12-23',1.100,100,'tencent_kline' FROM fund_category");
    fixture.exec("INSERT INTO jkc_archive_authority(first_day,last_day) VALUES ('2024-12-23','2024-12-25')");
}
void reset(Connection& fixture,Pool& writer,const string& epoch) {
    fixture.exec("TRUNCATE jkc_ingest_job,jkc_ingest_attempt,jkc_ingest_roster,jkc_ingest_original,jkc_ingest_quote");
    Queue q(writer,epoch,false);
    q.seed(first);
    fixture.exec("UPDATE jkc_ingest_job SET state='expired' WHERE kind<>'realtime' OR slot<>54000");
    fixture.exec("UPDATE jkc_ingest_job SET budget=1 WHERE kind='realtime' AND slot=54000");
    fixture.exec(R"(
        INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
        VALUES('archive','2024-12-23',30600,'2024-12-24T08:30:00+08:00','2024-12-25T08:30:00+08:00',3)
    )");
    check(!q.claim("archive",first) && !q.wakeups().contains("archive"),"archive not delegated");
}
void disconnect(Connection& fixture) {
    // The executable accepts no DSN argument. Operate only on this fixture's
    // backend, the exact session lock and a single known non-owner.
    auto r=fixture.exec(R"(
        SELECT pg_terminate_backend(pid) ok FROM pg_locks l
          WHERE locktype='advisory' AND granted AND classid=1246446381 AND objid=3 AND objsubid=2
            AND database=(SELECT oid FROM pg_database WHERE datname=current_database()
                           AND datname='test_ownership')
            AND pid IN (SELECT pid FROM pg_stat_activity WHERE usename='test_market'
                         AND datname='test_ownership' AND client_addr IS NULL)
    )");
    check(r.size()==1 && r.get(0,"ok")=="t","exactly one injected disconnect");
    until([&]{return fixture.exec("SELECT FROM pg_locks WHERE locktype='advisory' AND granted "
                         "AND classid=1246446381 AND objid=3").empty();},800ms,"server released marker");
}
void verify(Connection& fixture,int attempt) {
    auto row=fixture.exec(R"(
        SELECT j.attempt FROM jkc_ingest_job j JOIN jkc_ingest_attempt a ON a.job_id=j.id AND a.attempt=j.attempt
          JOIN jkc_ingest_quote q ON q.batch_id='jkc-'||j.id||'-'||a.attempt
           WHERE j.kind='realtime' AND j.slot=54000 AND a.state='complete' AND j.state=a.state
             AND q.phase='closing' AND q.quotes->'510025'->>'realtime_price'='1.112'
             AND j.result->>'batch_id'=q.batch_id
    )");
    check(row.size()==1 && std::stoi(row.get(0,"attempt"))==attempt,"first close acknowledged exactly once");
    check(fixture.exec("SELECT FROM jkc_ingest_original WHERE source='tencent_quote' AND sha256=encode(sha256(body),'hex')").size()==1,
          "only one set of accepted original bytes");
    check(fixture.exec("SELECT FROM jkc_ingest_job WHERE kind='archive' AND state='ready' AND attempt=0").size()==1
          && fixture.exec("SELECT FROM jkc_archive_revision").empty(),"archive switch off despite active authority");
    check(fixture.exec("SELECT FROM jkc_ingest_attempt WHERE state='abandoned'").size()==std::size_t(attempt-1),
          "abandoned predecessor remains auditable");
}
void starvation(Connection& fixture,const string& dsn) {
    Pool writer(dsn,2);
    auto epoch=enter_writer(writer);
    reset(fixture,writer,epoch);
    auto startup=inspect_startup(writer,day,false);
    check(startup.at("archive_acl")==false && startup.at("archive_enabled")==false &&
          startup.at("archive_authorized")==true && startup.at("mode")=="writer_running","limited preflight");
    check(inspect_startup(writer,day,true).at("mode")=="permissions","no archive by changing only a flag");
    std::atomic<int> taken=0;
    auto occupy=[&] {
        auto db=writer.acquire();
        ++taken;
        db.exec("SELECT pg_sleep(5.6)");
    };
    auto a=std::async(std::launch::async,occupy);
    auto b=std::async(std::launch::async,occupy);
    until([&]{return taken==2;},1s,"two slow statements entered");
    check(probe_writer(writer,epoch,false)==WriterState::busy,"saturation is not a lost epoch");
    std::atomic<Second> clock=first;
    Quotes provider;
    Watch w;
    auto supervisor=std::async(std::launch::async,[&]{w.run(writer,provider,epoch,clock);});
    until([&]{return w.busy.load()>0;},1200ms,"pool busy observed");
    check(!w.lost && provider.hits==0 && fixture.exec("SELECT FROM jkc_ingest_attempt").empty(),"no claim during starvation");
    clock=first+6;
    a.get();b.get();supervisor.get();
    check(w.complete && !w.lost && provider.hits==1 && probe_writer(writer,epoch,false)==WriterState::held,
          "supervisor resumed its first closing slot");
    verify(fixture,1);
    std::cout<<"pool_starvation connections=2 busy_ms=5600 restarts=0 first_close_attempt=1 published=1\n";
}

void interrupted_fetch(Connection& fixture,const string& dsn) {
    Pool old(dsn,2);
    auto epoch=enter_writer(old);
    reset(fixture,old,epoch);
    Quotes stale,fresh;
    stale.hold=true;
    stale.price="1.105";
    Watch previous,next;
    std::atomic<Second> clock=first;
    auto stalled=std::async(std::launch::async,[&]{previous.run(old,stale,epoch,clock);});
    until([&]{return stale.hits==1;},3s,"first request started");
    disconnect(fixture);
    clock=first+2;
    {
        Pool successor(dsn,2);
        auto other=enter_writer(successor);
        check(other!=epoch && probe_writer(successor,epoch,false)==WriterState::lost,"successor cannot validate a stale epoch");
        next.run(successor,fresh,other,clock);
        check(next.complete && !next.lost && fresh.hits==1,"fresh fetch after premature disconnect");
        until([&]{return previous.lost.load();},4s,"old supervisor notices confirmed loss");
        stale.hold=false;
        stalled.get();
        check(!previous.complete && probe_writer(old,epoch,false)==WriterState::lost,"new pooled backend does not heal lost ownership");
        verify(fixture,2);
    }
    Pool restart(dsn,2);
    auto current=enter_writer(restart);
    Queue restored(restart,current,false);
    restored.adopt(clock+2);
    restored.seed(clock+2);
    check(!restored.claim("realtime",clock+2),"restart after commit cannot double-write");
    std::cout<<"disconnect_during_fetch lost="<<previous.lost<<" uncertain="<<previous.unknown
             <<" stale_commits=0 takeover_seconds=2 fresh_requests=1 duplicate_claims=0\n";
}

void interrupted_commit(Connection& fixture,const string& dsn) {
    Pool old(dsn,2),replacement(dsn,2);
    auto epoch=enter_writer(old);
    reset(fixture,old,epoch);
    Queue queue(old,epoch,false);
    auto job=queue.claim("realtime",first);
    check(job && job->attempt==1,"claim before commit fault");
    auto holder=old.acquire();
    check(holder.exec("SELECT FROM pg_locks WHERE pid=pg_backend_pid() AND classid=1246446381 AND objid=3").size()==1,
          "keeper independent of the write transaction");
    fixture.exec(R"(
        CREATE FUNCTION pause_first_close() RETURNS trigger LANGUAGE plpgsql AS $$
          BEGIN PERFORM pg_advisory_xact_lock(190002,7); RETURN NEW; END $$
    )");
    fixture.exec("CREATE TRIGGER hold_write BEFORE INSERT ON jkc_ingest_quote FOR EACH ROW EXECUTE FUNCTION pause_first_close()");
    fixture.exec("SELECT pg_advisory_lock(190002,7)");
    Quotes wire;
    Context ctx{old,wire,[]{return first;}};
    auto writing=std::async(std::launch::async,[&]{
        try {run_realtime(ctx,*job);return false;}
        catch(const WriterLost&) {return true;}
    });
    until([&]{return !fixture.exec("SELECT FROM pg_locks WHERE classid=190002 AND objid=7 AND NOT granted").empty();},
          1500ms,"stop after raw insert and before publication");
    disconnect(fixture);
    auto fresh=enter_writer(replacement);
    Queue successor(replacement,fresh,false);
    bool held=false;
    try {successor.adopt(first+1);} catch(const DbError& e) {held=e.sqlstate()=="55P03";}
    fixture.exec("SELECT pg_advisory_unlock(190002,7)");
    bool lost=writing.get();
    check(held && lost && fixture.exec("SELECT FROM jkc_ingest_original").empty() &&
        fixture.exec("SELECT FROM jkc_ingest_quote").empty(),"lost epoch cannot publish even before lease expires");
    fixture.exec("DROP TRIGGER hold_write ON jkc_ingest_quote");
    successor.adopt(first+2);
    auto next=successor.claim("realtime",first+2);
    check(next && next->attempt==2,"handover after safe rollback");
    Quotes new_wire;
    Context warm{replacement,new_wire,[]{return first+2;}};
    auto receipt=run_realtime(warm,*next);
    // Simulate exit before the outer dispatcher can send any acknowledgment.
    check(receipt.finalized && receipt.state=="complete","replacement owns first close");
    verify(fixture,2);
    std::cout<<"disconnect_during_commit takeover_wait=1 stale_quotes=0 stale_raw=0 next_attempt=2\n";
}
void authority_drift(Connection& fixture,const string& dsn) {
    Pool worker(dsn,2);
    auto epoch=enter_writer(worker);
    reset(fixture,worker,epoch);
    Queue market(worker,epoch,false);
    auto denied=[&](const string& grant,const string& revoke) {
        fixture.exec(grant);
        auto startup=inspect_startup(worker,day,false);
        check(startup.at("mode")=="writer_scope" && startup.at("can_start")==false,
              "privilege drift must disable the market-only worker");
        check(probe_writer(worker,epoch,false)==WriterState::scope,"live grant recheck");
        bool refused=false;
        try {market.claim("realtime",first);} catch(const WriterScope&) {refused=true;}
        check(refused && fixture.exec("SELECT FROM jkc_ingest_attempt").empty(),
              "reject a new claim on an over-privileged connection");
        fixture.exec(revoke);
        check(probe_writer(worker,epoch,false)==WriterState::held,"exact grants restored");
    };
    for (string rule:{"INSERT ON jkc_archive_revision","INSERT(batch_id) ON jkc_archive_revision",
         "UPDATE(state) ON jkc_archive_revision","INSERT(day) ON jkc_archive_excerpt_release",
         "UPDATE(first_day) ON jkc_archive_authority","UPDATE(state) ON archive_daily",
         "UPDATE(activated_at) ON archive_activation","TRIGGER ON jkc_archive_revision"}) {
        denied("GRANT "+rule+" TO test_market","REVOKE "+rule+" FROM test_market");
    }
    denied("GRANT INSERT(receipt) ON jkc_archive_revision TO PUBLIC",
           "REVOKE INSERT(receipt) ON jkc_archive_revision FROM PUBLIC");
    Pool other(dsn,1);
    int pid=0;
    {
        auto conn=other.acquire();
        pid=std::stoi(conn.exec("SELECT pg_backend_pid() id").get(0,"id"));
    }
    check(fixture.exec(R"(
        SELECT pg_terminate_backend(pid) ok FROM pg_stat_activity
          WHERE pid=$1 AND usename='test_market' AND datname='test_ownership'
            AND client_addr IS NULL AND state='idle'
    )",{std::to_string(pid)}).get(0,"ok")=="t","drop spare synthetic PG session");
    fixture.exec("GRANT INSERT(receipt) ON jkc_archive_revision TO test_market");
    auto result=probe_writer(other,epoch,false);
    if (result==WriterState::unknown) result=probe_writer(other,epoch,false);
    check(result==WriterState::scope,"a fresh pooled session revalidates privileges");
    Quotes provider;
    Context ctx{worker,provider,[]{return first;}};
    bool scope=false;
    supervise(ctx,[&](const Json& event) {scope=event.value("stage","")=="writer_scope";},epoch,false);
    check(scope && provider.hits==0,"supervisor stops without a request on scope drift");
    fixture.exec("REVOKE INSERT(receipt) ON jkc_archive_revision FROM test_market");

    auto job=market.claim("realtime",first);
    check(job && !job->archive_enabled,"job carries role mode");
    fixture.exec("CREATE TRIGGER drift_before_publish BEFORE INSERT ON jkc_ingest_quote "
                 "FOR EACH ROW EXECUTE FUNCTION pause_first_close()");
    fixture.exec("SELECT pg_advisory_lock(190002,7)");
    auto writing=std::async(std::launch::async,[&]{
        try {execute_claim(ctx,*job);return false;} catch(const WriterScope&) {return true;}
    });
    until([&]{return !fixture.exec("SELECT FROM pg_locks WHERE classid=190002 AND objid=7 AND NOT granted").empty();},
          2s,"intercept write before publication");
    fixture.exec("GRANT INSERT ON jkc_archive_revision TO test_market");
    fixture.exec("SELECT pg_advisory_unlock(190002,7)");
    check(writing.get() && fixture.exec("SELECT FROM jkc_ingest_quote").empty()
         && fixture.exec("SELECT FROM jkc_ingest_original").empty()
         && fixture.exec("SELECT FROM jkc_ingest_attempt WHERE state='running'").size()==1,
         "drift during commit rolls back raw bytes, quote and success receipt");
    fixture.exec("REVOKE INSERT ON jkc_archive_revision FROM test_market");
    fixture.exec("DROP TRIGGER drift_before_publish ON jkc_ingest_quote");
    std::cout<<"role_drift preflights=9 new_claims=0 reconnect=refused raw=0 quotes=0 acknowledgements=0\n";
}
} // namespace
int main(int argc,char** argv) {
    try {
        if (argc!=2 || !View(argv[1]).starts_with("/tmp/ingest-pg-") ||
            View(argv[1]).find_first_not_of("/-abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")!=View::npos)
            throw std::runtime_error("private socket required");
        const string dsn="host="+string(argv[1])+" port=25434 dbname=test_ownership user=";
        Pool setup(dsn+"test_fixture",1);
        auto fixture=setup.acquire();
        seed(fixture);
        starvation(fixture,dsn+"test_market");
        interrupted_fetch(fixture,dsn+"test_market");
        interrupted_commit(fixture,dsn+"test_market");
        authority_drift(fixture,dsn+"test_market");
        std::cout<<"PASS isolated writer ownership\n";
        return 0;
    } catch(const std::exception& e) {std::cerr<<"FAILED: "<<e.what()<<'\n';return 1;}
}
