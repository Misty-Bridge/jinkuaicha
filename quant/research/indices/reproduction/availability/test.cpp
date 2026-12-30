#include "health.hpp"
#include <unistd.h>
#include <fstream>
#include <iostream>

using namespace std;
using namespace jkc::ingest;
using namespace idx::tick;

static int checks=0;
void expect(bool condition){
    if(!condition)throw runtime_error("gate assertion "+to_string(checks+1));
    ++checks;
}
struct Tape final:Source{
    string data;
    string get(Feed type,string_view,int)override{
        if(type!=Feed::assets)throw runtime_error("feed");
        if(data.empty())throw FeedError("timeout");
        return data;
    }
    void pause(int)override{throw runtime_error("no retries");}
};
string q(string id,string stamp){
    return "v_"+id+"=\"1~benchmark~"+id.substr(2)+"~103~100"+string(26,'~')+stamp+"~0~3\";";
}
int main()try{
    namespace fs=std::filesystem;
    string name=(fs::temp_directory_path()/"index-test-XXXXXX").string();
    if(!mkdtemp(name.data()))throw runtime_error("temp");
    Path root=name;
    struct Cleanup{Path path;~Cleanup(){error_code ec;fs::remove_all(path,ec);}} cleanup{root};
    Tape feed;
    string ids="sh000300,sz399006";
    Millis start=1000*quote_time("20261224101000");
    auto sample=[&](string body,Millis begin,bool closing=false){
        feed.data=body;
        int calls=0;
        capture(root,ids,feed,[&](){return begin+100*calls++;},closing);
    };
    auto check=[&](int seq,Millis at,string mode="intraday"){
        auto record=idx::availability::check(root,seq,at,mode,ids);
        expect(record["selection"].is_null());
        expect(record["formal_eligible"]==false);
        expect(record.dump().find("\"level\"")==string::npos);
        return record;
    };
    auto a=q("sh000300","20261224100958"),b=q("sz399006","20261224101000");
    // This suite must exercise iconv even when the host locale is UTF-8.
    // An ASCII-only replay cannot detect a missing Jammy GB18030 module.
    const string gb="\xbb\xa6\xc9\xee";
    expect(decode_page(gb)=="沪深");
    a.replace(a.find("benchmark"),9,gb);
    sample(a+b,start);
    auto pending=check(1,start+199);
    expect(pending["data_status"]=="pending"&&!pending.contains("received_ms"));
    auto ok=check(1,start+200);
    expect(ok["index_ready"]==true&&ok["data_status"]=="ready");
    expect(ok["spread_ms"]==2000&&ok["rows"][0]["arrival_delay_ms"]==2100);
    expect(ok["rows"][0]["age_ms"]==2200&&ok["validation_delay_ms"]==100);
    auto ex=check(1,start+118001);
    expect(ex["data_status"]=="expired"&&ex["available"]==1&&ex["spread_ms"].is_null());
    expect(check(1,start+201,"close")["data_status"]=="input_missing");
    expect(idx::availability::check(root,1,start+201,"intraday","sz399006,sh000300")["index_ready"]==false);
    sample(a,start+2000);
    auto miss=check(2,start+2300);
    expect(miss["data_status"]=="input_missing"&&miss["available"]==1);
    expect(check(2,start+150000)["reasons"].size()==2);
    sample("",start+4000);
    expect(check(3,start+4300)["failure"]=="timeout");
    auto close=1000*quote_time("20261224150000");
    sample(q("sh000300","20261224150001")+q("sz399006","20261224150000"),close+1500,true);
    expect(check(4,close+2000,"close")["index_ready"]==true);
    expect(check(4,close+120000,"close")["data_status"]=="expired");
    expect(check(4,close+300000,"close")["data_status"]=="expired");
    // An old build may have rejected a quote the current parser accepts.
    // Simulate the last entry with a valid checksum but different sealed data.
    auto load=[&](const string& name){
        ifstream in(root/"4"/name);
        return Json::parse(in);
    };
    const auto original=load("receipt.json");
    auto replace=[&](const Json& record){
        auto bytes=record.dump()+"\n";
        ofstream(root/"4"/"receipt.json",ios::binary)<<bytes;
        ofstream(root/"4"/"receipt.sha256",ios::binary)<<sha256(bytes)<<"\n";
    };
    for(auto key:{"status","source_ms","quote_sha256","previous_close","id","level","currency"}){
        auto drift=original;
        drift["rows"][1][key]=nullptr;
        replace(drift);
        auto gate=check(4,close+2000,"close");
        expect(gate["index_ready"]==false&&gate["available"]==1);
        expect(gate["rows"][1]["status"]=="not_verified_at_seal");
    }
    for(auto key:{"accepted","status","mode","build_sha256","received_at","rights","source"}){
        auto drift=original;
        drift[key]=nullptr;
        replace(drift);
        expect(check(4,close+2000,"close")["index_ready"]==false);
    }
    replace(original);
    expect(check(4,close+2000,"close")["index_ready"]==true);
    const auto acquisition=load("acquisition.json");
    ofstream(root/"4"/"acquisition.json")<<"{}";
    expect(check(4,close+2000,"close")["data_status"]=="input_missing");
    ofstream(root/"4"/"acquisition.json")<<acquisition.dump();
    expect(check(4,close+2000,"close")["index_ready"]==true);
    ofstream(root/"4"/"receipt.json",ios::app)<<" ";
    expect(check(4,close+2000,"close")["data_status"]=="input_missing");
    expect(check(5,close+2000)["data_status"]=="input_missing");
    // Hold the decision clock fixed. Each case has its own synthetic tape,
    // so no later observation can be substituted for a missed slot.
    const string eight="sh000300,sh000016,sh000905,sh000852,sz399006,sh000928,sh000932,sh000933";
    const auto required=symbols(eight);
    struct Slot{string at,stamp;};
    for(Slot s: {Slot{"103000","102959"},Slot{"113000","112959"},Slot{"143000","142959"}}){
        const Millis decision=1000*quote_time("20261224"+s.at);
        for(int delay:{-1,0,1}){
            auto path=root/("scenario-"+s.at+"-"+to_string(delay));
            feed.data.clear();
            for(const auto& id:required)feed.data+=q(id,"20261224"+s.stamp);
            int calls=0;
            auto recorded=capture(path,eight,feed,[&]{return decision-200+delay+100*calls++;},false);
            expect(recorded.at("sealed_ms")==decision+delay);
            const auto frozen=idx::availability::check(path,1,decision,"intraday",eight);
            expect(frozen.at("formal_eligible")==false&&frozen.at("selection").is_null());
            if(delay>0){
                expect(frozen.at("data_status")=="pending"&&frozen.at("index_ready")==false);
                expect(frozen.at("rows").empty()&&!frozen.contains("receipt_sha256"));
                expect(!frozen.contains("input_sha256")&&!frozen.contains("source"));
            }else{
                expect(frozen.at("data_status")=="ready"&&frozen.at("available")==8);
                expect(frozen.at("spread_ms")==0&&frozen.at("rows")[7].at("age_ms")==1000);
                expect(frozen.at("sealed_ms")<=frozen.at("decision_ms"));
            }
        }
        auto path=root/("incomplete-"+s.at);
        feed.data.clear();
        for(size_t i=1;i<required.size();++i)feed.data+=q(required[i],"20261224"+s.stamp);
        int calls=0;
        capture(path,eight,feed,[&]{return decision-400+100*calls++;},false);
        const auto partial=idx::availability::check(path,1,decision,"intraday",eight);
        expect(partial.at("index_ready")==false&&partial.at("available")==7);
        expect(partial.at("spread_ms").is_null()&&partial.at("data_status")=="input_missing");
        expect(partial.at("rows")[0].at("status")=="missing"&&partial.at("selection").is_null());
    }
    cout<<checks<<" checks pass\n";
}catch(const exception& e){cerr<<e.what()<<"\n";return 1;}
