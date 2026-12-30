#include "health.hpp"
#include "../cn_calendar.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <set>
#include <string>

namespace idx::availability {
using namespace std;
using namespace jkc::ingest;
using tick::Millis;
using tick::Json;

static string clock_phase(Millis d){
    using namespace std::chrono;
    sys_days local=floor<days>(sys_time<milliseconds>{milliseconds{d}}+hours{8});
    auto open=cn_session(local);
    if(!open)return "unverified_day";
    if(!*open)return "closed";
    auto s=second_of(d/1000);
    if(s<at(9,30))return "preopen";
    if(s<=at(11,30))return "morning";
    if(s<at(13))return "lunch";
    if(s<at(15))return "afternoon";
    if(s<at(15,2))return "close_window";
    return "after_close";
}

static bool expired(string_view reason) {
    return reason=="old_day"||reason=="stale"||reason=="out_of_session"||
           reason=="lunch"||reason=="after_close"||reason=="close_window_expired"||
           reason=="not_close";
}

// Re-reading uses the *current* shared parser and may only remove eligibility.
// Preserve rejected rows across parser changes. A verified raw payload alone
// does not mean a usable value was actually recorded by the decision time.
static Json load_record(const tick::Path& file,string_view digest={}){
    namespace fs=std::filesystem;
    if(fs::is_symlink(file)||!fs::is_regular_file(file)||fs::file_size(file)>1024*1024)
        throw runtime_error("record");
    ifstream in(file,ios::binary);
    string body((istreambuf_iterator<char>(in)),{});
    if(!in||body.size()!=fs::file_size(file)||(!digest.empty()&&sha256(body)!=digest))
        throw runtime_error("changed record");
    return strict_json(body);
}

static Json at_seal(const tick::Path& root,Millis seq,const Json& batch){
    const auto dir=root/to_string(seq);
    if(filesystem::is_symlink(root)||filesystem::is_symlink(dir))throw runtime_error("journal");
    const auto record=load_record(dir/"receipt.json",batch.at("receipt_sha256").get<string>());
    const auto acq=load_record(dir/"acquisition.json");
    if(!acq.is_object()||record.at("decision_ms")!=record.at("sealed_ms")||
       record.at("sealed_at")!=tick::timestamp(record.at("sealed_ms").get<Millis>())||
       record.at("formal_eligible")!=false||record.at("rights")!="local_research_only"||
       record.at("source")!="qt_public_cn"||record.at("freshness_ms")!=tick::freshness_ms||
       !record.at("rows").is_array()||record.at("rows").size()!=batch.at("rows").size()||
       !record.at("status").is_string()||!record.at("accepted").is_number_integer()||
       (record.contains("build_sha256")&&!record.at("build_sha256").is_string()))
        throw runtime_error("provenance");
    for(auto key:{"version","calendar","sequence","symbols","source","request_sha256",
                  "previous_receipt_sha256","input_sha256","started_ms","attempt_end_ms",
                  "received_ms","received_at","rights","formal_eligible","freshness_ms","failure"})
        if(acq.at(key)!=record.at(key))throw runtime_error("acquisition");
    for(auto key:{"build_sha256","mode","blocked_until_ms"})
        if((acq.contains(key)||record.contains(key))&&acq.at(key)!=record.at(key))
            throw runtime_error("acquisition");
    if(!record.at("received_ms").is_null()&&
       record.at("received_at")!=tick::timestamp(record.at("received_ms").get<Millis>()))
        throw runtime_error("clock");
    return record;
}

static bool unchanged(const Json& row,const Json& original){
    for(auto key:{"status","id","source_ms","source_time","unit","currency",
                  "level","previous_close","quote_sha256"})
        if(!original.contains(key)||row.at(key)!=original.at(key))return false;
    return true;
}

Json check(const tick::Path& root,Millis sequence,Millis decision,const string& mode,const string& requested) {
    if(sequence<1||decision<0||decision>tick::now_ms()||(mode!="close"&&mode!="intraday"))
        throw invalid_argument("invalid request");
    const auto ids=tick::symbols(requested);
    const auto phase=clock_phase(decision);
    Json out={{"schema","ml10.input.v3.1"},{"evidence","local_forward"},
              {"formal_eligible",false},{"index_ready",false},{"data_status","input_missing"},
              {"selection",nullptr},{"sequence",sequence},{"decision_ms",decision},
              {"decision_at",tick::timestamp(decision)},{"decision_phase",phase},{"expected_mode",mode},
              {"required",ids},{"available",0},{"spread_ms",nullptr},{"rows",Json::array()}};
    Json batch;
    try{batch=tick::read(root,sequence,decision);}
    catch(const exception&){
        out["reasons"]={"missing_or_unverified_receipt"};
        return out;
    }
    if(batch.at("status")=="pending"){
        out["data_status"]="pending";
        out["reasons"]={"not_yet_sealed"};
        return out; // no metadata about a future response
    }
    Json sealed_record;
    try{sealed_record=at_seal(root,sequence,batch);}
    catch(const exception&){
        out["reasons"]={"unverified_original"};
        return out;
    }
    for(auto key:{"mode","version","calendar","build_sha256","received_ms","sealed_ms",
                  "request_sha256","input_sha256","receipt_sha256","source","failure"})
        out[key]=batch.contains(key)?batch.at(key):Json(nullptr);
    if(batch.at("symbols")!=requested||batch.at("mode")!=mode||batch.at("rows").size()!=ids.size()){
        out["reasons"]={"pool_order_or_mode"};
        return out; // never project a subset from an unexpected batch
    }
    const bool seen=!batch.at("received_ms").is_null();
    const auto received=seen?batch.at("received_ms").get<Millis>():Millis{};
    const auto sealed=batch.at("sealed_ms").get<Millis>();
    if(seen)out["validation_delay_ms"]=sealed-received;
    size_t accepted=0;
    Millis earliest=0,latest=0;
    set<string> faults;
    for(size_t i=0;i<ids.size();++i){
        auto& row=batch.at("rows").at(i);
        auto status=row.at("status").get<string>();
        Json detail={{"id",ids[i]},{"source_ms",row.at("source_ms")},
                     {"age_ms",nullptr},{"arrival_delay_ms",nullptr},{"same_day",nullptr}};
        if(row.at("id")!=ids[i])status="wrong_id";
        if(!row.at("source_ms").is_null()&&seen){
            auto stamp=row.at("source_ms").get<Millis>();
            detail["same_day"]=day_of(stamp/1000)==day_of(decision/1000);
            detail["age_ms"]=decision-stamp;
            detail["arrival_delay_ms"]=received-stamp;
            if(status=="ok"){
                if(!unchanged(row,sealed_record.at("rows").at(i)))status="not_verified_at_seal";
                else if(stamp>received||received>sealed||sealed>decision)status="time_order";
                else if(decision-stamp>tick::freshness_ms)status="stale";
                else if(row.at("quote_sha256").is_null()||row.at("level").is_null()||
                        row.at("previous_close").is_null())status="quote_unverified";
                else {
                    if(!earliest||stamp<earliest)earliest=stamp;
                    if(!latest||stamp>latest)latest=stamp;
                    ++accepted;
                }
            }
        }else if(status=="ok")status="missing_clock";
        detail["status"]=status;
        if(status!="ok")faults.insert(status);
        out["rows"].push_back(std::move(detail));
    }
    if(accepted==ids.size()){
        if(batch.at("status")!="ok"||sealed_record.at("status")!="ok"||
           sealed_record.at("accepted")!=ids.size()||!sealed_record.at("failure").is_null())
            faults.insert("aggregate_failure");
        const string build=sealed_record.value("build_sha256","");
        if(build.size()!=64||build.find_first_not_of("0123456789abcdef")!=string::npos)
            faults.insert("missing_build_hash");
    }
    out["available"]=accepted;
    // A partial spread is not the dispersion of the complete frozen vector.
    if(accepted==ids.size())out["spread_ms"]=latest-earliest;
    out["reasons"]=faults;
    if(faults.empty()&&accepted==ids.size()){
        out["index_ready"]=true;
        out["data_status"]="ready";
    }else if(!faults.empty()&&all_of(faults.begin(),faults.end(),expired)){
        out["data_status"]="expired";
    }
    return out;
}
}
