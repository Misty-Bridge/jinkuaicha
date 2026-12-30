#include "fx.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <unistd.h>

using namespace std;
using namespace jkc::ingest;
using namespace idx::delivery;
namespace fs=std::filesystem;
static int count_checks=0;
void expect(bool ok,const string& why){
    if(!ok)throw runtime_error("H10 "+to_string(count_checks+1)+": "+why);
    ++count_checks;
}
void reject(auto fn){
    try{fn();}catch(const exception&){expect(true,"negative");return;}
    expect(false,"accepted malformed");
}
string fixture(string base="7.0000",string holiday="ND"){
    auto opening="<div>Release Date: July 6, 2026 </div><h3>Foreign Exchange Rates -- H.10 Weekly</h3>"
                 "<div>(Rates in currency units per U.S. dollar except as noted by an asterisk)</div>"s;
    string rows="<table><tr><th>COUNTRY</th><th>CURRENCY</th><th>Jun. 29</th><th>Jun. 30</th>"
                "<th>Jul. 1</th><th>Jul. 2</th><th>Jul. 3</th></tr>";
    rows+="<tr><th>CHINA, P.R.</th><td>YUAN</td><td>7.01</td><td>7.02</td><td>7.10</td><td>"+base+"</td><td>ND</td></tr>";
    rows+="<tr><th>HONG KONG</th><td>DOLLAR</td><td>7.88</td><td>7.87</td><td>7.90</td><td>8.00</td><td>"+holiday+"</td></tr></table>";
    return opening+rows;
}
int main(int argc,char** argv)try{
    const auto first=1000*quote_time("20260707050000");
    if(argc!=1 && argc!=4)return 2;
    if(argc==4){
        auto parsed=fed::extract(read_file(argv[1]),first);
        expect(parsed.at("released_on_ny")=="2026-07-06","real release");
        expect(parsed.at("to")=="2026-07-02"&&parsed.at("fixings")[4].at("status")=="ND","real ND");
        expect(parsed["fixings"][3]["cny_per_usd"]==argv[2]&&
               parsed["fixings"][3]["hkd_per_usd"]==argv[3],"real legs");
    }
    string name=(fs::temp_directory_path()/"ml10-fed-XXXXXX").string();
    if(!mkdtemp(name.data()))throw runtime_error("tmp");
    Path home=name;
    struct Cleanup{Path p;~Cleanup(){error_code ec;fs::remove_all(p,ec);}} clean{home};
    auto item=fed::extract(fixture(),first);
    expect(item["fixings"].size()==5&&item["fixings"][4]["status"]=="ND","length");
    expect(item["fixings"][4]["cny_per_hkd"].is_null(),"ND blank");
    expect(abs(item["fixings"][3]["cny_per_hkd"].get<double>()-.875)<1e-14,"ratio");
    expect(abs(item["hkd_cny_change"].get<double>()-(.875/(7.10/7.90)-1))<1e-14,"both legs");
    reject([&]{fed::extract(fixture("0.00"),first);});
    reject([&]{fed::extract(fixture("7","7"),first);});
    reject([&]{fed::extract(fixture("NaN"),first);});
    reject([&]{fed::extract(fixture()+fixture(),first);});
    reject([&]{fed::extract(fixture(),first-2LL*86400000);});
    reject([&]{fed::extract(fixture(),first+14LL*86400000);});
    for(string id:{"Jul. 1","YUAN","CHINA, P.R.","HONG KONG","COUNTRY","H.10 Weekly","per U.S. dollar"}){
        auto raw=fixture();raw.replace(raw.find(id),id.size(),"bad");
        reject([&]{fed::extract(raw,first);});
    }
    int requests=0;
    Ms wall=first;
    fed::Reply response{200,0,fixture()};
    auto call=[&](bool update=true){
        return fed::run(home,update,[&](){++requests;return response;},[&](){return wall;});
    };
    auto one=call();
    expect(requests==1&&one.at("status")=="ready","ready");
    expect(!one.at("formal_eligible").get<bool>()&&one["first_visible_ms"].is_null(),"scope");
    ++wall;expect(one==call()&&requests==1,"no repeated request");
    expect(one==call(false)&&requests==1,"read only");
    auto old=read_file(home/"indices/fx/head.json");
    wall=one.at("next_ms").get<Ms>();
    response.bytes=fixture()+"\n";
    auto replay=call();expect(requests==2&&one["version"]==replay["version"],"same numerical version");
    expect(one["received_ms"]==replay["received_ms"]&&one["input_sha256"]==replay["input_sha256"],"first receipt preserved");
    save(home/"indices/fx/head.json",old,true);
    expect(call()==replay&&requests==2,"recover journal");
    wall=replay.at("next_ms").get<Ms>();
    response.bytes=fixture("7.001");
    auto revision=call();expect(revision["version"]!=one["version"]&&requests==3,"revision");
    wall=revision.at("next_ms").get<Ms>();
    response={429,2LL*86400000,{}};
    auto paused=call();
    expect(!paused.contains("series")&&paused.at("status")=="source_paused","denied");
    wall+=86400000;expect(call()==paused&&requests==4,"respect retry after");
    wall=paused.at("next_ms").get<Ms>();
    response={503,0,{}};
    auto failure=call();
    expect(failure["status"]=="fetch_failed"&&!failure.contains("series"),"no stale data");
    wall=failure.at("next_ms").get<Ms>();
    response={200,0,"not a report"};
    auto invalid=call();
    expect(invalid["status"]=="unverified_release"&&!invalid.contains("series"),"malformed");
    wall=invalid.at("next_ms").get<Ms>();response={200,0,fixture()};
    auto again=call();
    expect(again["status"]=="ready","verified recovery");
    wall=first+15LL*86400000;
    auto expired=call(false);
    expect(expired["status"]=="expired"&&!expired.contains("series"),"staleness");
    cout<<count_checks<<" H10 checks\n";
}catch(const exception& e){cerr<<e.what()<<"\n";return 1;}
