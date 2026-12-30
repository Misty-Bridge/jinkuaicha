#include "tick.hpp"
#include "cn_calendar.hpp"
#include "index.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <array>
#include <charconv>
#include <exception>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>

namespace idx::tick {
using namespace jkc::ingest;
using namespace std::chrono;
namespace fs=std::filesystem;
using std::string;
using std::string_view;
using std::to_string;
using std::runtime_error;

Millis now_ms(){
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}
string timestamp(Millis t){
    string iso=iso_time(t/1000);
    return iso.substr(0,19)+"."+to_string(1000+t%1000).substr(1)+"+08:00";
}

std::vector<string> symbols(const string& ids) {
    if(ids.empty()||ids.size()>9*max_symbols)throw runtime_error("symbol_count");
    std::vector<string> names;
    std::set<string> seen;
    for(auto id:split(ids,',')){
        if(id.size()!=8||!(id.starts_with("sh000")||id.starts_with("sz399"))||
           id.find_first_not_of("0123456789",2)!=id.npos||
           !seen.emplace(id).second)throw runtime_error("invalid_symbol");
        names.emplace_back(id);
    }
    return names;
}

namespace {
std::string request_digest(const string& ids){
    return sha256("https://qt.gtimg.cn/q="+ids);
}
std::string session_phase(Millis when){
    using namespace std::chrono;
    auto d=floor<days>(sys_time<milliseconds>{milliseconds{when}}+hours{8});
    auto trading=cn_session(d);
    if(!trading)return "calendar_unknown";
    if(!*trading)return "holiday";
    int sec=second_of(when/1000);
    if(sec<at(9,30))return "preopen";
    if(sec>at(11,30)&&sec<at(13))return "lunch";
    if(sec>at(15))return "after_close";
    return sec>=at(13)?"afternoon":"morning";
}

struct Fields {
    string time;
    std::optional<double> previous;
};

// Decode only the previous level and time of rejected quotes for audit.
// parse_assets below remains authoritative for identity and numeric checks.
std::map<string,Fields> diagnostic(const string& raw){
    auto decoded=decode_page(raw);
    std::map<string,Fields> out;
    for(auto expr:split(decoded,';')){
        auto row=trim(expr);
        auto p=row.find("=\"");
        if(!row.starts_with("v_")||p==row.npos||p<4||row.size()<p+3||row.back()!='"')continue;
        auto fields=split(string_view(row).substr(p+2,row.size()-p-3),'~');
        string id=row.substr(2,p-2);
        auto &f=out[id];
        if(fields.size()>30){
            f.time=fields[30];
            f.previous=decimal(fields[4]);
        }
    }
    return out;
}
bool in_close(Millis instant) {
    auto sec=second_of(instant/1000);
    auto d=floor<days>(sys_time<milliseconds>{milliseconds{instant}}+hours{8});
    return cn_session(d).value_or(false)&&sec>=at(15)&&sec<at(15,2);
}
string reason(Millis stamp,Millis received,Millis decision,const string& phase,bool closing){
    if(stamp>received)return "future_source";
    if(day_of(stamp/1000)!=day_of(received/1000)||
       day_of(stamp/1000)!=day_of(decision/1000))return "old_day";
    if(closing){
        if(!in_close(decision))return "close_window_expired";
        if(!in_close(stamp))return "not_close";
        return "ok";
    }
    if(phase!="morning"&&phase!="afternoon")return phase;
    auto source_phase=session_phase(stamp);
    if(phase!=source_phase)return "out_of_session";
    if(decision-stamp>freshness_ms)return "stale";
    return "ok";
}
}

Json evaluate(const Json& meta,const string& raw,Millis decision){
    auto seq=meta.at("sequence").get<Millis>();
    auto seal=meta.at("sealed_ms").get<Millis>();
    if(decision<seal)return {{"sequence",seq},{"decision_ms",decision},{"version",version},
                             {"status","pending"},{"rows",Json::array()}};
    auto received=meta.at("received_ms").is_null()?Millis{}:meta.at("received_ms").get<Millis>();
    auto start=meta.at("started_ms").get<Millis>();
    auto end=meta.at("attempt_end_ms").get<Millis>();
    auto ids=meta.at("symbols").get<string>();
    const auto mode=meta.value("mode","intraday");
    if(mode!="close"&&mode!="intraday")throw runtime_error("mode");
    const bool closing=mode=="close";
    if(meta.at("version")!=version||meta.at("calendar")!=calendar_id||
       meta.at("request_sha256")!=request_digest(ids)||end<start||seal<end||
       (received&&(received!=end||raw.empty()||meta.at("input_sha256")!=sha256(raw)))||
       (!received&&(!raw.empty()||!meta.at("input_sha256").is_null())))throw runtime_error("provenance");
    auto keys=symbols(ids);
    std::set<string> requested(keys.begin(),keys.end());
    AssetSet valid;
    std::map<string,Fields> fields;
    auto phase=session_phase(decision);
    string rejection;
    if(!received) rejection="unavailable";
    else {
        try {
            valid=parse_assets(raw,requested,decision/1000);
            fields=diagnostic(raw);
        } catch(const std::exception&){rejection="invalid_payload";}
    }
    Json result=meta;
    result["decision_ms"]=decision;
    result["session"]=closing&&in_close(decision)?"close_window":phase;
    result["mode"]=mode;
    result["rows"]=Json::array();
    size_t count=0;
    for(auto& id:keys){
        Json row={{"id",id},{"currency","CNY"},{"unit","index_points"},
                  {"source_time",nullptr},{"source_ms",nullptr},{"level",nullptr},
                  {"previous_close",nullptr},{"quote_sha256",nullptr}};
        string state=rejection;
        if(state.empty()){
            state="missing";
            auto it=fields.find(id);
            if(it!=fields.end()){
                state="invalid_time";
                std::optional<Millis> stamp;
                try{stamp=1000*quote_time(it->second.time);}catch(const std::exception&){}
                if(stamp){
                    row["source_time"]=it->second.time;
                    row["source_ms"]=*stamp;
                    state=reason(*stamp,received,decision,phase,closing);
                    if(state=="ok"){
                        auto midnight_cn=midnight(day_of(decision/1000));
                        Session s{true,midnight_cn+at(9,30),midnight_cn+at(15)};
                        std::optional<Quote> quote;
                        if(closing){
                            // Exchange dissemination in the close window may
                            // carry a source stamp just after 15:00. It is not
                            // a tradable 15:00 observation or a final fixing.
                            if(auto it=valid.find(id);it!=valid.end())
                                quote=Quote{it->second.at,received/1000,it->second.price};
                        }else quote=live_cn(valid,id,s,received/1000,decision/1000,current_asset);
                        if(!quote||!it->second.previous||*it->second.previous<=0||
                           1000*quote->timestamp!=*stamp)state="invalid_quote";
                        else{
                            row["level"]=quote->level;
                            row["previous_close"]=*it->second.previous;
                            row["quote_sha256"]=valid.at(id).digest;
                            ++count;
                        }
                    }
                }
            }
        }
        row["status"]=state;
        result["rows"].push_back(std::move(row));
    }
    result["accepted"]=count;
    result["status"]=count==keys.size()?"ok":count?"partial":rejection.empty()?"degraded":rejection;
    return result;
}


namespace {
struct Handle {
    int fd;
    Handle(const Path& path,int flags) : fd(::open(path.c_str(),flags|O_NOFOLLOW|O_CLOEXEC,0600)) {
        if(fd<0)throw runtime_error("journal_open");
    }
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    ~Handle(){::close(fd);}
};
void save(const Path& p,string_view data){
    Handle h(p,O_WRONLY|O_CREAT|O_EXCL);
    while(!data.empty()){
        auto n=::write(h.fd,data.data(),data.size());
        if(n<=0)throw runtime_error("journal_write");
        data.remove_prefix(n);
    }
    if(::fsync(h.fd))throw runtime_error("journal_sync");
}
string load(const Path& p){
    if(fs::is_symlink(p)||!fs::is_regular_file(p)||fs::file_size(p)>4*1024*1024)throw runtime_error("journal_file");
    std::ifstream in(p,std::ios::binary);
    string out((std::istreambuf_iterator<char>(in)),{});
    if(!in||out.size()!=fs::file_size(p))throw runtime_error("journal_read");
    return out;
}
struct Entry{
    Json data;
    string hash,raw;
};
Entry entry(const Path& root,Millis sequence){
    auto path=root/to_string(sequence);
    if(sequence<1||fs::is_symlink(path))throw runtime_error("sequence");
    auto bytes=load(path/"receipt.json");
    auto hash=sha256(bytes);
    if(hash+"\n"!=load(path/"receipt.sha256"))throw runtime_error("receipt_digest");
    auto data=strict_json(bytes);
    if(data.at("sequence")!=sequence)throw runtime_error("sequence");
    auto raw=load(path/"raw.bin");
    if(!raw.empty()&&data.at("input_sha256")!=sha256(raw))throw runtime_error("payload_digest");
    if(raw.empty()&&!data.at("input_sha256").is_null())throw runtime_error("payload_empty");
    return {data,hash,raw};
}
Millis head(const Path& root){
    Millis last=0;
    for(auto&i:fs::directory_iterator(root)){
        auto name=i.path().filename().string();
        if(name.starts_with('.'))continue;
        Millis n{};
        auto [p,ec]=std::from_chars(name.data(),name.data()+name.size(),n);
        if(ec!=std::errc{}||p!=name.data()+name.size()||n<1||to_string(n)!=name||n>1000000000)
            throw runtime_error("journal_contents");
        last=std::max(n,last);
    }
    return last;
}
}

Json capture(const Path& root,const string& ids,Source& source,const Wall& wall,bool closing){
    symbols(ids); // fail before any external I/O
    fs::create_directories(root);
    if(fs::is_symlink(root))throw runtime_error("bad_root");
    Handle guard(root/".writer",O_CREAT|O_RDWR);
    if(flock(guard.fd,LOCK_EX|LOCK_NB)!=0)throw runtime_error("journal_busy");
    auto last=head(root);
    Json prev=nullptr;
    Millis prior=0,blocked_until=0;
    if(last){
        auto e=entry(root,last);
        prev=e.hash;
        prior=e.data.at("sealed_ms").get<Millis>();
        blocked_until=e.data.value("blocked_until_ms",Millis{0});
    }
    Millis start=wall();
    if(start<prior+1000)throw runtime_error("rate_or_clock");
    const auto seq=last+1;
    string raw;
    string failure;
    Second hold=0;
    if(start<blocked_until)failure="source_paused";
    else if(closing&&!in_close(start))failure="outside_close_window";
    else try{raw=source.get(Feed::assets,ids,timeout_ms);}
    catch(const FeedError& e){
        failure=e.what();
        if(failure=="source_paused")hold=std::max<Second>(3600,e.retry_after);
    }
    const Millis end=wall();
    if(end<start)throw runtime_error("clock_rollback");
    if(raw.empty()&&failure.empty())failure="no_body";
    if(hold>0)blocked_until=end+1000*hold;
    Json meta={{"build_sha256",ML10_BUILD_ID},{"version",version},{"sequence",seq},{"calendar",calendar_id},
               {"mode",closing?"close":"intraday"},{"blocked_until_ms",blocked_until},
               {"started_ms",start},{"attempt_end_ms",end},
               {"received_ms",nullptr},{"received_at",nullptr},
               {"symbols",ids},{"source","qt_public_cn"},{"request_sha256",request_digest(ids)},
               {"previous_receipt_sha256",prev},{"input_sha256",nullptr},
               {"rights","local_research_only"},{"formal_eligible",false},
               {"freshness_ms",freshness_ms},{"failure",nullptr}};
    if(!raw.empty()){
        meta["received_ms"]=end;
        meta["received_at"]=timestamp(end);
        meta["input_sha256"]=sha256(raw);
    }else meta["failure"]=failure;
    auto stage=root/(".partial-"+to_string(seq)+"-"+to_string(start));
    if(!fs::create_directory(stage))throw runtime_error("stage");
    save(stage/"raw.bin",raw);
    save(stage/"acquisition.json",meta.dump()+"\n");
    // Source is immutable at this point. Include validation time in the unlock.
    meta["sealed_ms"]=end;
    (void)evaluate(meta,raw,end);
    auto seal=wall();
    if(seal<end)throw runtime_error("clock_rollback");
    meta["sealed_ms"]=seal;
    meta["sealed_at"]=timestamp(seal);
    auto output=evaluate(meta,raw,seal);
    auto bytes=output.dump()+"\n";
    save(stage/"receipt.json",bytes);
    save(stage/"receipt.sha256",sha256(bytes)+"\n");
    fs::rename(stage,root/to_string(seq));
    return output;
}

Json read(const Path& root,Millis seq,Millis decision){
    if(decision<0||decision>now_ms())throw runtime_error("future_decision");
    auto e=entry(root,seq);
    if(seq==1){
        if(!e.data.at("previous_receipt_sha256").is_null())throw runtime_error("first_receipt");
    }else{
        auto parent=entry(root,seq-1);
        if(e.data.at("previous_receipt_sha256")!=parent.hash||
           e.data.at("started_ms")<parent.data.at("sealed_ms"))throw runtime_error("sequence_gap");
    }
    auto out=evaluate(e.data,e.raw,decision);
    if(out.at("status")!="pending")out["receipt_sha256"]=e.hash;
    return out;
}
} // namespace idx::tick
