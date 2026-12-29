// Temporary Unix socket only. Fixtures prepare public schedule facts and
// inject faults. All application operations use restricted writer roles.
#include "jkc/ingest/takeover.hpp"
#include "jkc/ingest/realtime.hpp"
#include "jkc/ingest/estimate.hpp"
#include <tuple>
#include <iostream>
#include <set>

using namespace jkc;
using namespace jkc::ingest;
namespace {
using std::string;
using View=std::string_view;
int checks=0;
void check(bool ok,const char* reason){if(!ok)throw std::runtime_error(reason);++checks;}
const string date="2026-12-30";
const Second day=midnight(date);
Json packet(Pool& p,Second now) {
    auto plan=cutover_plan(p,date);
    auto stop=now-4;
    Json slots=Json::array();
    std::map<string,string> mapping={{"nav","fetch_nav"},{"maintenance","slow_query"},{"info","fetch_info"},
            {"realtime","fetch_realtime"},{"estimate","est_nav"},{"save_estimate","save_est_nav"},
            {"history","fetch_kline"}};
    for(auto& j:plan.at("planned")){
        auto kind=j.at("kind").get<string>();
        if(!mapping.contains(kind) || day+j.at("slot").get<int>()>stop ||
           parse_time(j.at("deadline").get<string>())<=stop)continue;
        slots.push_back({{"kind",kind},{"legacy_kind",mapping.at(kind)},{"slot",j.at("slot")},
           {"due_at",j.at("due_at")},{"deadline",j.at("deadline")},{"observed_at",iso_time(now-1)},
           {"state","complete"},{"evidence_sha256",sha256(j.dump())}});
    }
    return {{"schema","jkc.worker.cutover.v2"},{"legacy_log_id",0},{"day",date},{"timezone","Asia/Shanghai"},
       {"stopped_at",iso_time(stop)},{"checked_at",iso_time(now-1)},{"expires_at",iso_time(now+120)},
       {"plan_sha256",plan.at("plan_sha256")},{"legacy_sha256",sha256("synthetic drained owner")},
       {"legacy_active",false},{"pending",0},{"inflight",0},{"writers",0},{"slots",slots}};
}
#include "release.inc"
void test(const string& dsn){
    Pool setup(dsn+"test_fixture",1);
    auto fixture=setup.acquire();
    // Align the synthetic DB acceptance clock with the injected scheduler.
    fixture.exec("ALTER TABLE jkc_ingest_cutover ALTER COLUMN imported_at "
                 "SET DEFAULT '2026-12-30T09:11:10.750+08'::timestamptz");
    fixture.exec(R"(
        INSERT INTO trade_calendar SELECT d::date,extract(isodow FROM d)<=5
              AND d::date NOT BETWEEN DATE '2027-01-01' AND DATE '2027-01-03'
            FROM generate_series(date '2026-12-14',date '2027-01-08','1 day') d;
    )");
    fixture.exec("INSERT INTO jkc_archive_authority(first_day,last_day) VALUES('2026-12-20','2027-01-04')");
    fixture.exec(R"(
        INSERT INTO jkc_archive_revision(trade_date,revision,batch_id,request_hash,
            evidence_hash,state,expected,price_saved,saved,receipt)
        VALUES('2026-12-28',1,'manual-complete',repeat('a',64),repeat('b',64),'complete',1,1,1,'{}')
    )");
    const auto role=dsn+"test_market";
    Pool inspect(role,2);
    Second now=day+at(9,11,10);
    Clock clock=[&]{return now;};
    auto ok=packet(inspect,now);
    auto submit=[&](const Json& doc){
        Pool app(role,2);
        auto bytes=doc.dump();
        return take_over(app,date,bytes,clock,sha256(bytes));
    };
    auto reject=[&](Json doc,View reason){
        try{submit(doc);}catch(const CutoverError& e){check(e.what()==reason,"wrong rejection");return;}
        throw std::runtime_error("invalid handoff accepted");
    };
    reject(ok,"cutover_archive_unsettled");
    fixture.exec("INSERT INTO archive_daily(trade_date,due_at,state,run_id,updated_at) "
                 "VALUES('2026-12-29','2026-12-30T08:30:00+08','running','fixture','2026-12-29T18:00:00+08')");
    reject(ok,"cutover_archive_busy");
    fixture.exec("UPDATE archive_daily SET state='manual' WHERE trade_date='2026-12-29'");
    fixture.exec("INSERT INTO job_log(job_name,status,started_at) VALUES('fetch_nav','queued','2026-12-30T09:11:09+08')");
    reject(ok,"cutover_legacy_resumed");
    fixture.exec("TRUNCATE job_log RESTART IDENTITY");
    // Every observed legacy alias is a negative signal, even failure,
    // partial, or queue publication. Do not grant a success on this basis.
    const string cutoff=iso_time(now-4);
    auto watermark_ok=[&]{
        auto guard=inspect.acquire();
        return !legacy_blocked(guard,now-4,1);
    };
    for (auto name:{"scan_codes","fetch_info","fetch_info_queued","fetch_info_priority",
             "fetch_holdings_queued","fetch_nav_queued","fetch_realtime_queued","fetch_kline_queued",
             "fetch_zero","est_nav","est_nav_slice","est_nav_confirmed","est_nav_slice_confirmed",
             "save_est_nav_confirmed","daily_save_dispatch","slow_query","check_partitions",
             "check_calendar","reload_calendar","calendar","nav_order_v2","nav_order_floor_v2",
             "close_zero_v1","daily_save","save_est_nav","fetch_nav","fetch_holdings",
             "fetch_kline","fetch_realtime","archive_daily","manual_fetch_nav","fetch_realtime_acked",
             "backfill_fund_info","run_full_update","repair_nav_alignment","sync_fund_universe",
             "mv_refresh","cache_clear","fetch_info_manual","job_daily_save",
             "fetch_zero_ack","job_fetch_nav_confirmed","fetch_holdings_ack",
             "ops/mv-refresh","ops/cache-clear","exec","manual_realtime","manual_nav"}) {
        fixture.exec("INSERT INTO job_log(job_name,status,started_at) VALUES($1,'partial',$2)",{name,cutoff});
        auto proof=ok;proof["legacy_log_id"]=1;
        reject(proof,"cutover_legacy_resumed");
        fixture.exec("TRUNCATE job_log RESTART IDENTITY");
    }
    for (Json bad:{Json(-1),Json(false),Json("0"),Json(0.5),Json(UINT64_MAX)}) {
        auto invalid=ok;invalid["legacy_log_id"]=bad;
        reject(invalid,"cutover_log_boundary");
    }
    {
        auto invalid=ok;
        invalid.erase("legacy_log_id");reject(invalid,"cutover_shape");
        invalid["legacy_log_id"]=5;
        reject(invalid,"cutover_legacy_resumed");
    }
    fixture.exec("INSERT INTO job_log(job_name,status,started_at,finished_at) VALUES"
       "('fetch_nav_queued','queued','2026-12-29T20:59:00-04:00','2026-12-30T01:11:05.999999Z')");
    check(watermark_ok(),"UTC instant just before stop");
    fixture.exec("UPDATE job_log SET finished_at='2026-12-30T01:11:06+00' WHERE id=1");
    check(!watermark_ok(),"stop second late UTC ACK");
    fixture.exec("INSERT INTO job_log(job_name,status,started_at) "
                 "SELECT 'non_market_noise','ok',$1::timestamptz FROM generate_series(1,240) n",{cutoff});
    check(!watermark_ok(),"not hidden by 240 noises");
    fixture.exec("UPDATE job_log SET finished_at='2026-12-30T01:11:05.999999Z' WHERE id=1");
    fixture.exec("INSERT INTO job_log(job_name,status,started_at) VALUES"
       "('backup_pg','success',$1),('backup_check','success',$1)",{cutoff});
    check(watermark_ok(),"independent backup and noise allowed");
    fixture.exec("INSERT INTO job_log(job_name,status,started_at) VALUES"
                 "('nav_order_v2','committed','2026-12-28T00:00:00+08')");
    check(!watermark_ok(),"backdated new id");
    fixture.exec("TRUNCATE job_log RESTART IDENTITY");
    fixture.exec("UPDATE archive_daily SET updated_at=$1",{cutoff});
    reject(ok,"cutover_legacy_resumed");
    fixture.exec("UPDATE archive_daily SET updated_at='2026-12-29T18:00:00+08'");
    auto review=[&](Second t) {
        auto body=packet(inspect,t);
        return take_over(inspect,date,body.dump(),[&]{return t;}).at("retained").get<int>();
    };
    check(review(day+at(8,55))==2,"08:55 NAV maintenance");
    check(review(day+at(9,0,4))==3 && review(now)==3,"09:00 info, roster is new-only");
    check(review(day+at(9,30,4))==5,"old realtime includes delayed slot");
    check(review(day+at(16,0,4))==4,"16:00 includes estimate and independent save");
    check(ok.at("slots").size()==3,"slot count");
    for(auto key:{"inflight","pending","writers"}){auto t=ok;t[key]=1;reject(t,"cutover_busy");}
    for(auto key:{"legacy_active","timezone","plan_sha256","day","checked_at","expires_at"}){
        auto t=ok;string k=key;
        if(k=="legacy_active"){t[key]=true;reject(t,"cutover_active");}
        if(k=="timezone" || k=="day"){t[key]="2026-12-29";reject(t,"cutover_day");}
        if(k=="plan_sha256"){t[key]=sha256("other plan");reject(t,"cutover_plan");}
        if(k=="checked_at"){t[key]=iso_time(now+1);reject(t,"cutover_stale");}
        if(k=="expires_at"){t[key]=iso_time(now);reject(t,"cutover_stale");}
    }
    auto t=ok;t["private"]="extra";reject(t,"cutover_shape");
    t=ok;t["slots"].erase(t["slots"].begin());reject(t,"cutover_missing");
    t=ok;t["slots"].push_back(ok["slots"][0]);reject(t,"cutover_slot");
    t=ok;t["slots"][0]["slot"]=at(20);reject(t,"cutover_slot");
    t=ok;t["slots"][1]["due_at"]=iso_time(now);reject(t,"cutover_mismatch");
    t=ok;t["slots"][1]["legacy_kind"]="wrong";reject(t,"cutover_mismatch");
    t=ok;t["slots"][0]["observed_at"]=iso_time(now+20);reject(t,"cutover_clock");
    t=ok;t["slots"][1]["evidence_sha256"]=t["slots"][0]["evidence_sha256"];reject(t,"cutover_evidence");
    for(auto state:{"queued","partial","unknown","still_running"}) {
        t=ok;t["slots"][0]["state"]=state;reject(t,"cutover_unresolved");
    }
    {
        auto expired=packet(inspect,day+at(9,55));
        for(auto& slot:expired["slots"])if(slot["kind"]=="nav")slot["state"]="failed_retryable";
        auto saved=now;now=day+at(9,55);
        reject(expired,"cutover_retry_expired");
        now=saved;
    }
    {
        bool mismatch=false;
        try {take_over(inspect,date,ok.dump()+"\n",clock,sha256(ok.dump()));}
        catch(const CutoverError& e){mismatch=View(e.what())=="cutover_digest";}
        check(mismatch,"pin includes final LF");
        auto duplicate=ok.dump();
        duplicate.insert(1,"\"pending\":0,");
        try {take_over(inspect,date,duplicate,clock);throw std::logic_error("duplicate");}
        catch(const CutoverError& e){check(View(e.what())=="cutover_json","duplicate JSON key");}
    }
    {
        Pool owner(role,2);
        auto epoch=enter_writer(owner);
        bool busy=false;
        try {submit(ok);}catch(const FeedError& e){busy=View(e.what())=="writer_running";}
        check(busy,"active instance");
        bool missing=false;
        try {require_cutover(owner,epoch,sha256(ok.dump()),now,false);}
        catch(const CutoverError& e){missing=View(e.what())=="cutover_required";}
        check(missing,"cannot run before import");
    }
    auto empty=[&]{
        check(fixture.exec("SELECT FROM jkc_ingest_job").empty() &&
              fixture.exec("SELECT FROM jkc_ingest_cutover").empty(),"rollback all");
    };
    empty();
    // The second clock read occurs after insert, seed and receipt readback.
    for(bool disconnect:{false,true}){
        bool failed=false;
        int n=0;
        try {
            Pool app(role,2);
            take_over(app,date,ok.dump(),[&]{
                if (++n==1)return now;
                if (!disconnect)return now+125;
                auto lost=fixture.exec("SELECT pg_terminate_backend(pid) lost FROM pg_stat_activity "
                      "WHERE datname=current_database() AND usename='test_market' AND state='idle in transaction'");
                check(lost.size()==1 && lost.get(0,"lost")=="t","single backend disconnect");
                return now;
            },sha256(ok.dump()));
        }catch(const CutoverError& e){failed=!disconnect && View(e.what())=="cutover_stale";}
         catch(const DbError&){failed=disconnect;}
        check(n==2 && failed,"fault after seed");
        empty();
    }
    {
        int reads=0;
        bool denied=false;
        try {
            Pool app(role,2);
            take_over(app,date,ok.dump(),[&]{
                if (++reads==2) fixture.exec("INSERT INTO job_log(job_name,status,started_at) "
                           "VALUES('daily_save_dispatch','failed','2026-12-29T00:00:00+08')");
                return now;
            },sha256(ok.dump()));
        } catch(const CutoverError& e) {denied=View(e.what())=="cutover_legacy_resumed";}
        check(reads==2 && denied,"late dispatch at settlement commit");
        empty();
        fixture.exec("TRUNCATE job_log RESTART IDENTITY");
    }
    {
        int reads=0;
        bool denied=false;
        try {
            Pool app(role,2);
            take_over(app,date,ok.dump(),[&]{return ++reads==3?now+126:now;},sha256(ok.dump()));
        } catch(const CutoverError& e) {denied=View(e.what())=="cutover_stale";}
        check(reads==3 && denied,"expiry during last activity check");
        empty();
    }
    for(auto& item:ok["slots"])if(item["kind"]=="info")item["state"]="failed_retryable";
    auto first=submit(ok);
    check(first.at("retained")==2 && first.at("eligible")==1 && first.at("state")=="settled","first handover");
    auto jobs=fixture.exec("SELECT FROM jkc_ingest_job").size();
    check(jobs>100 && fixture.exec("SELECT FROM jkc_ingest_attempt").empty(),"seed without new attempts");
    check(submit(ok).at("state")=="idempotent" && fixture.exec("SELECT FROM jkc_ingest_job").size()==jobs,
          "same bytes after lost ack");
    t=ok;t["legacy_sha256"]=sha256("different");reject(t,"cutover_conflict");
    check(fixture.exec("SELECT FROM jkc_ingest_job WHERE state='retained' AND attempt=0 "
                       "AND result->>'reason'='legacy_owner' AND kind IN ('nav','maintenance')").size()==2,
          "old completion is retained only");
    {
        Pool app(role,2);
        auto epoch=enter_writer(app);
        require_cutover(app,epoch,sha256(ok.dump()),now+500,false);
        bool mismatch=false;
        try{require_cutover(app,epoch,sha256("wrong"),now,false);}
        catch(const CutoverError& e){mismatch=View(e.what())=="cutover_required";}
        check(mismatch,"wrong digest on restart");
        Queue queue(app,epoch,false);
        check(!queue.claim("nav",now),"old NAV never reissued");
        auto old_activity=[&]{
            fixture.exec("INSERT INTO job_log(job_name,status,started_at,finished_at) VALUES"
               "('est_nav_slice_confirmed','success','2026-12-29T10:10:02Z',$1)",{cutoff});
        };
        auto blocked=[&](auto fn){
            try{fn();}
            catch(const LegacyActive&){return true;}
            return false;
        };
        old_activity();
        check(probe_writer(app,epoch,false)==WriterState::legacy,"running owner must stop");
        check(blocked([&]{require_cutover(app,epoch,sha256(ok.dump()),now,false);}),"restart blocked");
        check(blocked([&]{queue.seed(now);}),"no reseeding");
        check(blocked([&]{queue.recheck(now);}),"no recheck");
        check(blocked([&]{queue.adopt(now);}),"no adoption");
        check(blocked([&]{queue.claim("catalog",now);}),"no new attempts");
        check(fixture.exec("SELECT FROM jkc_ingest_attempt").empty(),"no attempt persisted");
        fixture.exec("TRUNCATE job_log RESTART IDENTITY");
        auto info=queue.claim("catalog",now);
        check(info && info->kind=="info" && info->attempt==1,"safe retry");
        check(blocked([&]{
            auto current=app.acquire();
            Transaction tx(current);
            fence(current,*info,now);
            current.exec("INSERT INTO jkc_ingest_issue(kind,day,code,source,reason) "
                       "VALUES ('info','2026-12-30','160001','name','pending_info')");
            old_activity();
            Queue::finish(current,*info,now,Outcome{"complete",Json::object()});
            tx.commit();
        }),"restarted legacy blocks transaction");
        check(fixture.exec("SELECT FROM jkc_ingest_issue").empty(),"stale business write rolled back");
        check(fixture.exec("SELECT FROM jkc_ingest_attempt WHERE state<>'running'").empty(),
              "no stale acknowledgment");
        fixture.exec("TRUNCATE job_log RESTART IDENTITY");
        auto roster=queue.claim("roster",now);
        check(roster && roster->kind=="roster","new-only slot");
        auto fresh=queue.claim("nav",day+at(10));
        check(fresh && fresh->slot==at(10),"future NAV preserved");
        auto db=app.acquire();
        bool denied=false;
        try{db.exec("UPDATE public.jkc_ingest_cutover SET cutover_day='2026-12-28'");}
        catch(const DbError& e){denied=e.sqlstate()=="42501";}
        check(denied,"no modification even for importer");
    }
    {
        publication_test(fixture,role,sha256(ok.dump()));
        Pool full(dsn+"test_ingest",2);
        auto epoch=enter_writer(full);
        require_cutover(full,epoch,sha256(ok.dump()),now+1,true);
        Queue q(full,epoch,true);
        fixture.exec("INSERT INTO jkc_ingest_roster(day,code,category) SELECT d::date,'160001','LOF' FROM "
                    "(VALUES('2026-12-28'),('2026-12-29'),('2026-12-31')) t(d)");
        fixture.exec("INSERT INTO jkc_ingest_recheck(day,code,reason) VALUES"
                     "('2026-12-28','160001','daily'),('2026-12-29','160001','name')");
        fixture.exec("INSERT INTO jkc_ingest_issue(day,kind,code,source,reason) "
                     "VALUES('2026-12-29','archive','160001','name','missing')");
        q.seed(now+1);q.recheck(now+1);
        check(fixture.exec("SELECT FROM jkc_ingest_job WHERE day<'2026-12-30' OR kind='repair'").empty(),
              "prior terminal or manual jobs cannot leak into archive or repair");
        fixture.exec("INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget) "
                     "VALUES('archive','2026-12-29',30600,'2026-12-30T08:30:00+08','2027-01-02T00:00:00+08',4)");
        check(!q.claim("archive",now),"stale archive blocked even after a direct stale seed");
        auto next=midnight("2026-12-31")+at(8,30);
        auto current=q.claim("archive",next);
        check(current && current->day=="2026-12-30","newly owned trading day scheduled exactly once");
        fixture.exec("UPDATE jkc_ingest_attempt a SET result=a.result-'writer_epoch' FROM jkc_ingest_job j "
                     "WHERE j.id=a.job_id AND j.day='2026-12-30' AND j.kind='realtime' AND j.slot=54000");
        ReleaseFeed source;
        Context context{full,source,[&]{return next;}};
        bool rejected=false;
        try {run_archive(context,*current);} catch(const FeedError& e){rejected=View(e.what())=="no_accepted_close";}
        check(rejected && fixture.exec("SELECT FROM jkc_archive_revision WHERE trade_date='2026-12-30'").empty() &&
              fixture.exec("SELECT FROM fund_daily WHERE trade_date='2026-12-30' AND fetch_batch_id IS NOT NULL").empty(),
              "archive transaction rolls back if the residual closing batch lacks a receipt");
        fixture.exec("UPDATE jkc_ingest_attempt a SET result=j.result FROM jkc_ingest_job j "
                     "WHERE j.id=a.job_id AND j.day='2026-12-30' AND j.kind='realtime' AND j.slot=54000");
        q.finish(*current,next,Outcome{"manual",{{"reason","synthetic_no_prices"}}});
        auto holiday=midnight("2027-01-01")+at(8,30);
        q.seed(holiday);
        auto last=q.claim("archive",holiday);
        check(last && last->day=="2026-12-31" && last->slot==at(8,30),"New Year restores previous trade");
        check(fixture.exec("SELECT FROM jkc_archive_revision").size()==1,"old revision untouched");
        check(fixture.exec("SELECT FROM jkc_ingest_job WHERE day='2027-01-01' AND kind='realtime'").empty(),
              "no holiday quotes");
    }
    std::cout<<"PASS cutover checks="<<checks<<" retained=2 safe_retry=1 future_nav=1 "
             <<"rollback_expiry=1 rollback_disconnect=1 old_claims=0 holiday_archive=2026-12-31 "
             <<"publication_days=3 estimate_atomic=1 close_fenced=1\n";
}
}
int main(int argc,char**argv){
    try {
        check(argc==2 && View(argv[1]).starts_with("/tmp/ingest-pg-") &&
              View(argv[1]).find_first_not_of("/-abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==View::npos,
              "private socket");
        test("host="+string(argv[1])+" port=25434 dbname=test_cutover user=");
        return 0;
    }catch(const DbError& e){std::cerr<<"cutover SQLSTATE "<<e.sqlstate()<<'\n';}
     catch(const std::exception& e){std::cerr<<"cutover fixture "<<e.what()<<" after "<<checks<<'\n';}
    return 1;
}
