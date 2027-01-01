// Offline operator-side bridge. It cannot contact PostgreSQL, stop processes,
// grant roles, run a worker or infer completion from missing log records.
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace jkc::handover {
using Json=nlohmann::json;
using View=std::string_view;
using Time=std::int64_t;
static constexpr Time offset=8*3600;
static constexpr std::size_t cap=256*1024;
static constexpr std::size_t packet_cap=128*1024;
using Key=std::pair<std::string,int>;

struct EvidenceError { const char* reason; };
static void need(bool ok,const char* reason) {
    if (!ok) throw EvidenceError{reason};
}

static std::string sha(View bytes) {
    std::array<unsigned char,EVP_MAX_MD_SIZE> hash{};
    unsigned int n=0;
    need(EVP_Digest(bytes.data(),bytes.size(),hash.data(),&n,EVP_sha256(),nullptr)==1 && n==32,"digest");
    constexpr char hex[]="0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (unsigned i=0;i<n;++i) {
        result.push_back(hex[hash[i]>>4]);
        result.push_back(hex[hash[i]&15]);
    }
    return result;
}

static void digest(View x) {
    need(x.size()==64 && x.find_first_not_of("0123456789abcdef")==View::npos &&
         x.find_first_not_of('0')!=View::npos,"digest");
}

static Json parse(View bytes) {
    need(!bytes.empty() && bytes.size()<=cap && bytes.front()=='{',"input");
    std::vector<std::set<std::string>> fields;
    return Json::parse(bytes.begin(),bytes.end(),[&](int depth,Json::parse_event_t event,Json& value) {
        need(depth<=12,"depth");
        if (event==Json::parse_event_t::object_start) fields.emplace_back();
        if (event==Json::parse_event_t::key)
            need(!fields.empty() && fields.back().insert(value.get<std::string>()).second,"duplicate");
        if (event==Json::parse_event_t::object_end) {
            need(!fields.empty(),"structure"); fields.pop_back();
        }
        return true;
    });
}

static void exact(const Json& x,std::initializer_list<const char*> names) {
    need(x.is_object() && x.size()==names.size(),"fields");
    for(auto k:names) need(x.contains(k),"fields");
}

static const std::string& text(const Json& x,const char* k) {
    need(x.at(k).is_string(),"type");
    return x.at(k).get_ref<const std::string&>();
}

static int count(const Json& x,const char* k,int max=1000000) {
    need(x.at(k).is_number_unsigned() && x.at(k).get<std::uint64_t>()<=static_cast<std::uint64_t>(max),"count");
    return x.at(k).get<int>();
}

static bool flag(const Json& x,const char* k) {
    need(x.at(k).is_boolean(),"flag");
    return x.at(k).get<bool>();
}

static int digits(View s) {
    int n{};
    auto [end,ec]=std::from_chars(s.data(),s.data()+s.size(),n);
    need(!s.empty() && s.find_first_not_of("0123456789")==View::npos &&
         end==s.data()+s.size() && ec==std::errc{},"date");
    return n;
}

static Time midnight(View s) {
    using namespace std::chrono;
    need(s.size()==10 && s[4]=='-' && s[7]=='-',"day");
    auto y=digits(s.substr(0,4));
    auto md=year{y}/month{static_cast<unsigned>(digits(s.substr(5,2)))}/
                        day{static_cast<unsigned>(digits(s.substr(8,2)))};
    need(y>=2000 && y<=2100 && md.ok(),"day");
    return duration_cast<seconds>(sys_days{md}.time_since_epoch()).count()-offset;
}

static Time stamp(View s) {
    need(s.size()==25 && s[10]=='T' && s[13]==':' && s[16]==':' && s.substr(19)=="+08:00","time");
    auto h=digits(s.substr(11,2)),m=digits(s.substr(14,2)),v=digits(s.substr(17,2));
    need(h<24 && m<60 && v<60,"time");
    return midnight(s.substr(0,10))+h*3600+m*60+v;
}

// Legacy job names describe a specific scheduler operation, not free text.
static const std::map<std::string,std::string> mapping{
    {"scan","scan_codes"},{"info","fetch_info"},{"holdings","fetch_holdings"},
    {"nav","fetch_nav"},{"maintenance","slow_query"},{"realtime","fetch_realtime"},
    {"estimate","est_nav"},{"save_estimate","save_est_nav"},{"history","fetch_kline"}
};
static const std::set<std::string> added{"roster","adjusted","zero","archive"};
static const std::set<std::string> asynchronous{"info","holdings","nav","realtime","history"};

static std::map<Key,Json> expected(Json plan,Time day,Time stopped,View pin) {
    exact(plan,{"day","timezone","plan_sha256","trading","planned"});
    need(text(plan,"plan_sha256")==pin && midnight(text(plan,"day"))==day &&
         text(plan,"timezone")=="Asia/Shanghai","wrong_plan");
    plan.erase("plan_sha256");
    need(sha(plan.dump())==pin,"plan_hash");
    const bool trading=flag(plan,"trading");
    auto& jobs=plan.at("planned");
    need(jobs.is_array() && !jobs.empty() && jobs.size()<=1024,"plan_size");
    std::set<Key> visited;
    std::map<Key,Json> slots;
    int archives=0;
    for(const auto& job:jobs) {
        exact(job,{"kind","slot","due_at","deadline","budget"});
        auto kind=text(job,"kind");
        auto slot=count(job,"slot",86399);
        need(count(job,"budget",12)>0 && (mapping.contains(kind) || added.contains(kind)),"unknown_job");
        need(visited.emplace(kind,slot).second,"duplicate_job");
        auto due=stamp(text(job,"due_at")),end=stamp(text(job,"deadline"));
        need(due<end && due>=day+slot && end<=day+8*86400,"schedule");
        if(kind=="archive") {
            ++archives;
            need(due==day+86400+slot,"archive_day");
            continue;
        }
        need(due<day+86400 && end<=day+86400,"day_end");
        // Publication may be delayed. The older trigger can have fired already.
        if(mapping.contains(kind) && day+slot<=stopped && stopped<end)
            slots.emplace(Key{kind,slot},job);
    }
    need(archives==(trading?1:0) && visited.contains({"nav",0}),"missing_schedule");
    return slots;
}

struct Pins {
    View input,plan,legacy,worker,earlier,later;
};

static std::int64_t check_stop(const Json& x) {
    exact(x,{"inactive","restart_blocked","capture_complete","old_processes","new_processes",
             "inflight","pending","stream_length","writers","unresolved_dispatch","writer_locked",
             "pg_busy","receipts_conflicting","legacy_log_id","unit_sha256","queue_sha256","database_sha256"});
    need(flag(x,"inactive") && flag(x,"restart_blocked") && flag(x,"capture_complete")
         && !flag(x,"writer_locked"),"service_state");
    for(const char* key:{"old_processes","new_processes","inflight","pending","stream_length","writers",
            "unresolved_dispatch","pg_busy","receipts_conflicting"})
        need(count(x,key)==0,"not_drained");
    for(auto key:{"unit_sha256","queue_sha256","database_sha256"}) digest(text(x,key));
    // The advertised waterline is sampled after the legacy service drained.
    // Never derive or advance it from a post-stop query.
    const auto& high=x.at("legacy_log_id");
    need(high.is_number_integer() && (high.is_number_unsigned()
        ? high.get<std::uint64_t>()<=static_cast<std::uint64_t>(INT64_MAX)
        : high.get<std::int64_t>()>=0),"legacy_log_id");
    return high.get<std::int64_t>();
}

static void check_ledger(const Json& items,const Pins& pins,Time day) {
    need(midnight(pins.earlier)<midnight(pins.later) && midnight(pins.later)<day,"ledger_day");
    need(items.is_array() && items.size()==2,"ledger");
    std::size_t position=0;
    for (auto expected:{pins.earlier,pins.later}) {
        const Json& row=items.at(position++);
        exact(row,{"day","legacy_state","legacy_sha256","revision_count","revision_sha256"});
        need(text(row,"day")==expected && (text(row,"legacy_state")=="manual" ||
             text(row,"legacy_state")=="complete"),"ledger_unsettled");
        digest(text(row,"legacy_sha256"));
        if (count(row,"revision_count")>0) digest(text(row,"revision_sha256"));
        else need(row.at("revision_sha256").is_null(),"unexpected_revision");
    }
}

static std::string confirm(const Json& row,const std::string& kind) {
    auto state=text(row,"state");
    int tried=count(row,"started"),published=count(row,"published"),ack=count(row,"acked");
    int committed=count(row,"committed");
    bool safe=flag(row,"retry_safe"),covered=flag(row,"scope_verified");
    need(count(row,"pending")==0 && count(row,"conflicts")==0 && flag(row,"window_complete"),"ambiguous");
    digest(text(row,"scheduler_sha256"));
    digest(text(row,"settlement_sha256"));
    if (state=="complete") {
        need(covered && !safe && tried==1 && count(row,"failed")==0,"incomplete");
        if(asynchronous.contains(kind)) {
            need(published>0 && published==ack && ack==committed,"missing_ack");
        } else {
            need(!published && !ack && committed==1,"direct_outcome");
        }
    } else if (state=="unattempted" || state=="failed_retryable") {
        // Do not retry a partially published attempt. An empty table alone
        // does not establish that the legacy scheduler never made a request.
        const bool failed=state=="failed_retryable";
        need(safe && !covered && !published && !ack && !committed &&
             tried==static_cast<int>(failed) && count(row,"failed")==tried,"retry_uncertain");
    } else need(false,"unknown_outcome");
    return state;
}

static Json build(View bytes,const Pins& pins,Time now) {
    for(auto x:{pins.input,pins.plan,pins.legacy,pins.worker})digest(x);
    need(sha(bytes)==pins.input,"envelope_hash");
    auto doc=parse(bytes);
    exact(doc,{"plan","evidence"});
    auto& legacy=doc.at("evidence");
    exact(legacy,{"schema","day","timezone","plan_sha256","legacy_release_sha256","worker_sha256",
            "stopped_at","checked_at","expires_at","stop","protected_days","slots"});
    need(text(legacy,"schema")=="jkc.operator.handoff.v2" && text(legacy,"timezone")=="Asia/Shanghai"
         && text(legacy,"legacy_release_sha256")==pins.legacy && text(legacy,"worker_sha256")==pins.worker
         && text(legacy,"plan_sha256")==pins.plan,"source");
    auto day=midnight(text(legacy,"day")),stopped=stamp(text(legacy,"stopped_at"));
    auto checked=stamp(text(legacy,"checked_at")),expires=stamp(text(legacy,"expires_at"));
    need(day<=stopped && stopped<=checked && checked<=now && now<expires && expires<day+86400 &&
         expires-stopped<=300 && now-checked<=120,"stale");
    const auto waterline=check_stop(legacy.at("stop"));
    check_ledger(legacy.at("protected_days"),pins,day);
    auto open=expected(doc.at("plan"),day,stopped,pins.plan);
    auto& evidence=legacy.at("slots");
    need(evidence.is_array() && evidence.size()==open.size(),"coverage");
    Json slots=Json::array();
    for(const auto& row:evidence) {
        exact(row,{"day","kind","slot","legacy_kind","observed_at","state","started","published","acked",
              "committed","failed","pending","conflicts","window_complete","scope_verified","retry_safe",
              "scheduler_sha256","settlement_sha256"});
        auto kind=text(row,"kind");
        auto slot=count(row,"slot",86399);
        auto it=open.find({kind,slot});
        need(it!=open.end() && text(row,"day")==text(legacy,"day")
              && mapping.at(kind)==text(row,"legacy_kind"),"slot");
        auto observed=stamp(text(row,"observed_at"));
        need(observed>=stopped && observed<=checked && day+slot<=observed,"observation");
        auto state=confirm(row,kind);
        need(state=="complete" || now<stamp(text(it->second,"deadline")),"expired_retry");
        slots.push_back({{"kind",kind},{"slot",slot},{"due_at",it->second.at("due_at")},
                         {"deadline",it->second.at("deadline")},{"legacy_kind",mapping.at(kind)},
                         {"state",state},{"observed_at",text(row,"observed_at")},{"evidence_sha256",sha(row.dump())}});
        open.erase(it);
    }
    need(open.empty(),"missing_slot");
    std::sort(slots.begin(),slots.end(),[](const Json& a,const Json& b){
        if(a.at("slot")!=b.at("slot"))return a.at("slot")<b.at("slot");
        return a.at("kind")<b.at("kind");
    });
    Json output={{"schema","jkc.worker.cutover.v2"},{"day",text(legacy,"day")},{"timezone","Asia/Shanghai"},
        {"plan_sha256",pins.plan},{"stopped_at",text(legacy,"stopped_at")},{"checked_at",text(legacy,"checked_at")},
        {"expires_at",text(legacy,"expires_at")},{"legacy_sha256",sha(legacy.dump())},
        {"legacy_log_id",waterline},{"legacy_active",false},{"inflight",0},{"pending",0},{"writers",0},{"slots",std::move(slots)}};
    need(output.dump().size()<=packet_cap,"packet_size");
    return output;
}
} // namespace jkc::handover

#ifndef JKC_HANDOVER_FIXTURE
int main(int argc,char** argv) {
    using namespace jkc::handover;
    try {
        need(argc==8 && (View(argv[1])=="--review" || View(argv[1])=="--emit"),"arguments");
        std::string input(cap+1,'\0');
        std::cin.read(input.data(),static_cast<std::streamsize>(input.size()));
        need(std::cin.eof(),"input_size");
        input.resize(static_cast<std::size_t>(std::cin.gcount()));
        auto now=std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        auto packet=build(input,Pins{argv[2],argv[3],argv[4],argv[5],argv[6],argv[7]},now);
        std::string wire=packet.dump(); // No implicit trailing LF on the worker pipe.
        if (View(argv[1])=="--emit") std::cout<<wire;
        else std::cout<<Json{{"slots",packet.at("slots").size()},{"legacy_sha256",packet.at("legacy_sha256")},
                            {"legacy_log_id",packet.at("legacy_log_id")},{"packet_sha256",sha(wire)},{"bytes",wire.size()}}.dump()<<'\n';
        return std::cout ? 0 : 2;
    } catch(const EvidenceError& e) {
        std::cerr<<"handoff_rejected="<<e.reason<<'\n';
    } catch(...) { std::cerr<<"handoff_rejected=format\n"; }
    return 2;
}
#endif
