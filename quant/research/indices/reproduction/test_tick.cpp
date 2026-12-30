#include "tick.hpp"
#include "cn_calendar.hpp"
#include <iostream>
#include <fstream>
#include <unistd.h>
#include <algorithm>

namespace t=idx::tick;
namespace fs=std::filesystem;
using namespace jkc::ingest;
using namespace std;
using Json=t::Json;
static size_t checks=0;
static void require(bool test,const char* message) {
    if(!test)throw runtime_error(message);
    ++checks;
}
template<typename F>
void rejected(F f,const char* reason){
    try{f();}catch(const exception& e){require(e.what()==string(reason),reason);return;}
    throw runtime_error("unexpected success");
}

struct Fake final:Source{
    string payload;
    bool timeout=false;
    bool rate_limit=false;
    size_t calls=0;
    string get(Feed feed,string_view,int timeout_ms) override{
        require(feed==Feed::assets&&timeout_ms==t::timeout_ms,"adapter");
        ++calls;
        if(rate_limit)throw FeedError("source_paused",7200);
        if(timeout)throw FeedError("timeout");
        return payload;
    }
    void pause(int)override{throw runtime_error("no retries");}
};
static string quote(const string& symbol,const string& at,const string& price="102",
                    const string& prior="100",const string& pct="2"){
    vector<string> f(33);
    f[0]="1";f[1]="INDEX";f[2]=symbol.substr(2);f[3]=price;f[4]=prior;
    f[6]="0";f[30]=at;f[32]=pct;
    string result="v_"+symbol+"=\""+f.front();
    for(size_t j=1;j<f.size();++j)result+="~"+f[j];
    return result+"\";";
}
static t::Millis ms(string_view time){
    return 1000*quote_time(time);
}

int main() try {
    // This directory is private to the test binary. No public endpoint or
    // live journal is used, and a test timestamp is never exported.
    string templ=(fs::temp_directory_path()/"ml10-clock-XXXXXX").string();
    if(!mkdtemp(templ.data()))throw runtime_error("temp");
    const fs::path root=templ;
    struct Scope{fs::path root;~Scope(){error_code e;fs::remove_all(root,e);}} scope{root};

    auto s="sh000300"s, z="sz399006"s, key=s+","+z;
    auto stamp="20261224093200"s;
    auto start=ms(stamp)+100;
    Fake feed;
    auto capture=[&](t::Millis begin,const string& ids,bool closing=false){
        int index=0;
        auto wall=[&](){return begin+index++*50;};
        return t::capture(root,ids,feed,wall,closing);
    };
    for(string bad:{"", "510300", "sh510300", "sz159001","hkHSI","sh000300,",",sh000300",
                    "SH000300","sh00030 ", "sh000300,sh000300","sh000300&x"}){
        rejected([&]{capture(start,bad);},bad.empty()?"symbol_count":"invalid_symbol");
    }
    require(feed.calls==0,"invalid external call");
    string big;
    for(int i=0;i<49;i++)big+=(big.empty()?"":",")+string("sh000")+to_string(i+100);
    rejected([&]{capture(start,big);},"symbol_count");
    feed.payload=quote(s,stamp)+quote(z,stamp);
    auto one=capture(start,key);
    require(one.at("sequence")==1&&one.at("status")=="ok","accepted");
    require(one.at("accepted")==2&&one.at("rows")[0].at("level")==102,"all levels");
    require(one.at("rows")[0].at("previous_close")==100,"raw prior");
    require(one.at("input_sha256")==sha256(feed.payload)&&one.at("formal_eligible")==false,"receipt");
    require(one.at("received_at")=="2026-12-24T09:32:00.150+08:00","receipt precision");
    auto pending=t::read(root,1,start+99);
    require(pending.at("status")=="pending"&&pending.at("rows").empty()&&
            !pending.contains("input_sha256")&&!pending.contains("source_time"),"pending secrecy");
    require(t::read(root,1,start+100).at("accepted")==2,"unlock");
    require(t::read(root,1,ms(stamp)+120000).at("accepted")==2,"boundary");
    auto old=t::read(root,1,ms(stamp)+120001);
    require(old.at("rows")[0].at("status")=="stale"&&old.at("rows")[0].at("level").is_null(),"expired");
    require(t::read(root,1,ms("20261224120000")).at("rows")[0].at("status")=="lunch","break");
    require(t::read(root,1,ms("20261224130001")).at("rows")[0].at("status")=="out_of_session","morning");
    require(t::read(root,1,ms("20261224150500")).at("rows")[0].at("status")=="after_close","after");
    require(t::read(root,1,ms("20261225093201")).at("rows")[0].at("status")=="old_day","next day");
    rejected([&]{t::read(root,1,t::now_ms()+60000);},"future_decision");
    rejected([&]{capture(start+1099,key);},"rate_or_clock");
    require(feed.calls==1,"no extra requests");

    feed.payload=quote(z,stamp);
    auto partial=capture(start+1100,key);
    require(partial.at("status")=="partial"&&partial.at("rows")[0].at("status")=="missing","partial");
    require(partial.at("previous_receipt_sha256")==sha256(one.dump()+"\n"),"predecessor");
    feed.payload=quote(z,stamp)+quote(z,stamp);
    require(capture(start+2200,key).at("status")=="invalid_payload","duplicate");
    feed.payload=quote("sz399001",stamp);
    require(capture(start+3300,key).at("status")=="invalid_payload","unrequested");
    feed.payload=quote(s,"20261224093300");
    auto future=capture(start+4400,s);
    require(future.at("rows")[0].at("status")=="future_source","vendor clock");
    require(t::read(root,5,ms("20261224093305")).at("accepted")==0,"no retroactive unlock");
    feed.payload=quote(s,"20261223093200");
    require(capture(start+5500,s).at("rows")[0].at("status")=="old_day","old source");
    feed.payload=quote(s,"20261224093200","102","100","0.1");
    require(capture(start+6600,s).at("rows")[0].at("status")=="invalid_quote","bad ratio");
    feed.payload=quote(s,"20261224093200","102","0","2");
    require(capture(start+7700,s).at("rows")[0].at("level").is_null(),"zero base");
    feed.payload=quote(s,"20261224093200","nan");
    require(capture(start+8800,s).at("accepted")==0,"nan");
    feed.payload=quote(s,"20261224096000");
    require(capture(start+9900,s).at("rows")[0].at("status")=="invalid_time","time");
    feed.timeout=true;
    auto outage=capture(start+11000,s);
    require(outage.at("status")=="unavailable"&&outage.at("input_sha256").is_null()&&
            outage.at("received_ms").is_null()&&outage.at("failure")=="timeout","outage");
    feed.timeout=false;
    feed.payload=quote(s,"20261224150000");
    require(capture(ms("20261224150000"),s).at("status")=="ok","close second");
    auto close=ms("20261224150000");
    feed.payload=quote(s,"20261224145959");
    require(capture(close+2000,s,true).at("rows")[0].at("status")=="not_close","late intraday");
    feed.payload=quote(s,"20261224150001");
    auto closed=capture(close+4000,s,true);
    require(closed.at("session")=="close_window"&&closed.at("mode")=="close"&&
            closed.at("status")=="ok"&&closed.at("rows")[0].at("source_ms")==close+1000,"close mode");
    auto n=closed.at("sequence").get<t::Millis>();
    require(t::read(root,n,close+4099).at("status")=="pending","close pending");
    require(t::read(root,n,close+119999).at("status")=="ok","close last millisecond");
    require(t::read(root,n,close+120000).at("accepted")==0,"close cutoff");
    require(capture(close+6000,s).at("accepted")==0,"close cannot be intraday");
    auto calls=feed.calls;
    require(capture(close+120000,s,true).at("failure")=="outside_close_window"&&feed.calls==calls,"no late probe");
    feed.rate_limit=true;
    auto limited=capture(close+122000,s);
    require(limited.at("blocked_until_ms")==close+122050+7200000,"retry-after");
    feed.rate_limit=false;
    require(capture(close+132000,s).at("failure")=="source_paused"&&feed.calls==calls+1,"hold survives");
    feed.payload=quote(s,"20261226093000");
    require(capture(ms("20261226093001"),s).at("rows")[0].at("status")=="holiday","weekend");
    using namespace chrono;
    require(!idx::cn_session(sys_days{year{2026}/10/1}).value(),"holiday");
    require(idx::cn_session(sys_days{year{2026}/12/30}).value(),"open day");
    require(!idx::cn_session(sys_days{year{2027}/2/12}).value(),"new year");
    require(!idx::cn_session(sys_days{year{2028}/1/3}).has_value(),"unsupported year");

    ofstream(root/"2"/"raw.bin",ios::app)<<"x";
    rejected([&]{t::read(root,2,start+1200);},"payload_digest");
    ofstream(root/"1"/"receipt.json",ios::app)<<"x";
    rejected([&]{t::read(root,1,start+200);},"receipt_digest");
    cout<<"checks "<<checks<<" pass\n";
} catch(const exception& e){
    cerr<<e.what()<<'\n';
    return 1;
}
