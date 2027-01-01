// Offline unit tests. The fixture clock is absent from the operator executable.
#define JKC_HANDOVER_FIXTURE
#include "handoff.cpp"

namespace {
using namespace jkc::handover;
int assertions=0;
void check(bool value) {
    if(!value) throw std::logic_error("test assertion");
    ++assertions;
}
Json job(View kind,int slot,View due,View until,int attempts=1) {
    return {{"kind",kind},{"slot",slot},{"due_at",due},{"deadline",until},{"budget",attempts}};
}
const std::string legacy=sha("synthetic-legacy");
const std::string worker=sha("synthetic-current");
constexpr auto earlier="2024-12-18",later="2024-12-19",today="2024-12-20";
constexpr auto cut="2024-12-20T09:30:01+08:00", when="2024-12-20T09:30:05+08:00";
Time at=stamp("2024-12-20T09:30:29+08:00");
Json observation(View kind,int slot,View state) {
    auto k=std::string{kind};
    int committed=state=="complete" ? 1:0;
    int n=asynchronous.contains(k)?committed:0;
    return {{"day",today},{"slot",slot},{"kind",k},{"legacy_kind",mapping.at(k)},{"state",state},
        {"observed_at","2024-12-20T09:30:04+08:00"},{"started",state=="unattempted"?0:1},
        {"published",n},{"acked",n},{"committed",committed},{"pending",0},{"conflicts",0},
        {"failed",state=="failed_retryable"?1:0},{"window_complete",true},{"scope_verified",committed>0},
        {"retry_safe",!committed},{"settlement_sha256",sha(k+"-synthetic-result")},
        {"scheduler_sha256",sha(k+"-synthetic-clock")}};
}
Json sample() {
    auto planned=Json::array({
        job("nav",0,"2024-12-20T00:00:00+08:00","2024-12-20T01:55:00+08:00",3),
        job("nav",28800,"2024-12-20T08:00:00+08:00","2024-12-20T09:55:00+08:00",3),
        job("maintenance",29400,"2024-12-20T08:10:00+08:00","2024-12-20T23:55:00+08:00",3),
        job("info",32400,"2024-12-20T09:00:00+08:00","2024-12-20T12:00:00+08:00",3),
        job("roster",33000,"2024-12-20T09:10:00+08:00","2024-12-20T09:30:00+08:00",3),
        job("estimate",33900,"2024-12-20T09:25:00+08:00","2024-12-20T09:30:00+08:00",2),
        job("realtime",34200,"2024-12-20T09:30:05+08:00","2024-12-20T09:35:00+08:00",3),
        job("estimate",34200,"2024-12-20T09:30:00+08:00","2024-12-20T09:35:00+08:00",2),
        job("nav",36000,"2024-12-20T10:00:00+08:00","2024-12-20T11:55:00+08:00",3),
        job("zero",54900,"2024-12-20T15:15:00+08:00","2024-12-20T16:00:00+08:00"),
        job("archive",30600,"2024-12-21T08:30:00+08:00","2024-12-28T00:00:00+08:00",4)
    });
    Json plan={{"day",today},{"timezone","Asia/Shanghai"},{"trading",true},{"planned",planned}};
    plan["plan_sha256"]=sha(plan.dump());
    Json stop={{"inactive",true},{"restart_blocked",true},{"capture_complete",true},{"old_processes",0},
        {"new_processes",0},{"inflight",0},{"pending",0},{"stream_length",0},{"writers",0},
        {"unresolved_dispatch",0},{"writer_locked",false},{"pg_busy",0},{"receipts_conflicting",0},
        {"legacy_log_id",41},{"unit_sha256",sha("synthetic-stop")},{"queue_sha256",sha("synthetic-queue")},
        {"database_sha256",sha("synthetic-database")}};
    Json ledger=Json::array({
        {{"day",earlier},{"legacy_state","manual"},{"legacy_sha256",sha("synthetic-old-day")},
            {"revision_count",1},{"revision_sha256",sha("synthetic-single-revision")}},
        {{"day",later},{"legacy_state","complete"},{"legacy_sha256",sha("synthetic-next-day")},
            {"revision_count",0},{"revision_sha256",nullptr}}
    });
    Json evidence={{"schema","jkc.operator.handoff.v2"},{"day",today},{"timezone","Asia/Shanghai"},
        {"plan_sha256",plan["plan_sha256"]},{"legacy_release_sha256",legacy},{"worker_sha256",worker},
        {"stopped_at",cut},{"checked_at",when},{"expires_at","2024-12-20T09:34:30+08:00"},
        {"stop",stop},{"protected_days",ledger},
        {"slots",Json::array({observation("info",32400,"failed_retryable"),observation("nav",28800,"complete"),
            observation("maintenance",29400,"complete"),observation("estimate",34200,"unattempted"),
            observation("realtime",34200,"complete")})}};
    return {{"plan",plan},{"evidence",evidence}};
}
auto run(const Json& s,Time now=at) {
    auto wire=s.dump();
    auto digest=sha(wire);
    return build(wire,{digest,text(s.at("plan"),"plan_sha256"),legacy,worker,earlier,later},now);
}
template<class F> void rejected(F&& invoke) {
    try {invoke();} catch(const EvidenceError&) {++assertions;return;}
    throw std::logic_error("unexpected acceptance");
}
} // namespace

int main() {
 try {
    auto source=sample(),packet=run(source);
    check(packet.at("schema")=="jkc.worker.cutover.v2" && packet.at("legacy_log_id")==41);
    for (const Json& value:Json::array({0,42,INT64_MAX})) {
        auto doc=source;doc["evidence"]["stop"]["legacy_log_id"]=value;
        check(run(doc)["legacy_log_id"]==value);
    }
    for (const Json& value:Json::array({-1,UINT64_MAX,true,0.0,"41",nullptr})) {
        auto doc=source;doc["evidence"]["stop"]["legacy_log_id"]=value;
        rejected([&]{run(doc);});
    }
    {
        auto doc=source;doc["evidence"]["stop"].erase("legacy_log_id");rejected([&]{run(doc);});
        doc=source;doc["evidence"]["schema"]="jkc.operator.handoff.v1";rejected([&]{run(doc);});
    }
    auto& out=packet.at("slots");
    check(out.size()==5 && out.at(0).at("kind")=="nav");
    check(out.at(4).at("kind")=="realtime" && out.at(4).at("due_at")=="2024-12-20T09:30:05+08:00");
    check(out.at(3).at("state")=="unattempted" && out.at(2).at("state")=="failed_retryable");
    check(packet.dump()==run(source).dump() && packet.at("legacy_sha256")==sha(source.at("evidence").dump()));
    check(packet.dump().find("scheduler_sha256")==std::string::npos);
    for(auto k:{"old_processes","new_processes","inflight","pending","stream_length","writers","unresolved_dispatch",
                "pg_busy","receipts_conflicting"}) {
        auto doc=source;doc["evidence"]["stop"][k]=1;rejected([&]{run(doc);});
    }
    for(auto k:{"inactive","restart_blocked","capture_complete","writer_locked"}) {
        auto doc=source;doc["evidence"]["stop"][k]=std::string_view(k)=="writer_locked";rejected([&]{run(doc);});
    }
    for(auto k:{"plan_sha256","legacy_release_sha256","worker_sha256"}) {
        auto doc=source;doc["evidence"][k]=sha("different");rejected([&]{run(doc);});
    }
    for(auto k:{"queued","partial","failed","running","pending","unknown"}) {
        auto doc=source;doc["evidence"]["protected_days"][1]["legacy_state"]=k;rejected([&]{run(doc);});
        doc=source;doc["evidence"]["slots"][0]["state"]=k;rejected([&]{run(doc);});
    }
    for(auto k:{"unit_sha256","queue_sha256","database_sha256"}) {
        auto doc=source;doc["evidence"]["stop"][k]=std::string(64,'0');rejected([&]{run(doc);});
    }
    auto deny=[&](View key,Json value) {
        auto doc=source;
        doc[Json::json_pointer(std::string(key))]=std::move(value);
        rejected([&]{run(doc);});
    };
    deny("/evidence/slots/1/published",0);
    deny("/evidence/slots/1/acked",0);
    deny("/evidence/slots/1/committed",0);
    deny("/evidence/slots/1/started",0);
    deny("/evidence/slots/0/retry_safe",false);
    deny("/evidence/slots/0/committed",1);
    deny("/evidence/slots/1/window_complete",false);
    deny("/evidence/slots/1/conflicts",1);
    deny("/evidence/slots/1/slot",36000);
    deny("/evidence/slots/1/slot",0);
    deny("/evidence/slots/1/kind","archive");
    deny("/evidence/slots/1/kind","roster");
    deny("/evidence/slots/1/legacy_kind","fetch_kline");
    deny("/evidence/slots/1/observed_at","2024-12-20T07:59:59+08:00");
    deny("/evidence/slots/1/observed_at","2024-12-20T09:30:06+08:00");
    deny("/evidence/slots/2/committed",0);
    deny("/evidence/slots/3/started",1);
    deny("/evidence/slots/1",source.at("evidence").at("slots").at(0));
    deny("/evidence/slots/1/slot",true);
    deny("/evidence/slots/1/slot",28800.0);
    deny("/evidence/slots/1/slot",-1);
    deny("/evidence/stop/pending","0");
    deny("/evidence/slots/1/extra","not-allowed");
    deny("/evidence/slots",Json::array());
    deny("/evidence/protected_days/0/revision_sha256",nullptr);
    deny("/evidence/protected_days/0/day",later);
    deny("/evidence/protected_days/1/day",today);
    deny("/evidence/timezone","UTC");
    deny("/evidence/day","2024-12-21");
    deny("/evidence/day","2024-02-30");
    deny("/evidence/checked_at","2024-12-20T09:30:05Z");
    deny("/evidence/expires_at","2024-12-20T09:35:02+08:00");
    deny("/evidence/stopped_at","2024-12-20T09:30:13+08:00");
    deny("/plan/planned/0/budget",2);
    deny("/plan/trading",false);
    rejected([&]{run(source,stamp("2024-12-20T09:32:06+08:00"));});
    rejected([&]{run(source,stamp(cut));});
    rejected([&]{run(source,stamp("2024-12-20T09:34:30+08:00"));});
    rejected([&]{parse(R"({"key":0,"key":1})");});
    rejected([&]{parse(R"({"s":{"key":0,"\u006bey":1}})");});
    rejected([&]{parse("\xEF\xBB\xBF{}");});
    rejected([&]{parse(std::string(cap+1,'x'));});
    auto raw=source.dump();
    rejected([&]{build(raw+'\n',{sha(raw),text(source.at("plan"),"plan_sha256"),legacy,worker,earlier,later},at);});
    std::cout<<"synthetic handover evidence checks="<<assertions<<" accepted_slots="<<out.size()<<'\n';
    return 0;
 } catch(const EvidenceError& e) {
    std::cerr<<"fixture_error="<<e.reason<<'\n';
 } catch(...) { std::cerr<<"fixture_error=unexpected\n"; }
 return 1;
}
