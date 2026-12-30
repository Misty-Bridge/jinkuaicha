#include "study_pin.hpp"
// V3-S: operator-approved supplementary design. No fund observations here.
#include "jkc/ingest/source.hpp"
#include "../zones.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>

namespace fs=std::filesystem;
using namespace std;
using namespace jkc::ingest;
using J=nlohmann::json;

string original(const fs::path& file,string_view expected){
    if(!fs::is_regular_file(file)||fs::file_size(file)>1024*1024)throw runtime_error("source");
    ifstream in(file,ios::binary);
    string body((istreambuf_iterator<char>(in)),{});
    if(!in||sha256(body)!=expected)throw runtime_error("source digest");
    return body;
}

int main(int argc,char** argv)try{
    if(argc!=3)throw invalid_argument("index_freeze_s DATA NEW_OUT");
    const fs::path data=argv[1],out=argv[2],stage=out.string()+".staging";
    if(fs::exists(out)||fs::exists(stage))throw runtime_error("new directory required");
    const string base=study_pin("prior_manifest");
    const string lag=study_pin("lag_manifest");
    const auto v3=strict_json(original(data/"early-v3/manifest.json",base));
    const auto lagged=strict_json(original(data/"early-v3-lagBond1/manifest.json",lag));
    if(lagged.at("parent_manifest_sha256")!=base||lagged.at("lag_domestic_sessions")!=1)
        throw runtime_error("lag rule");
    J m={{"version","ml10.early.v3s.1"},{"parent_sha256",base},{"parent_lag_sha256",lag},
         {"primary","price8.csv"},{"comparators",{"price12.csv","price12_lagBond1.csv"}},
         {"unit",v3.at("unit")},{"formal_eligible",false},{"label_inputs",false},
         {"evidence","scenario"},{"retrospective_vintage",true},{"year_holdout",2024},
         {"decision_zone",v3.at("decision_zone")},{"pricing_clock",v3.at("pricing_clock")},
         {"assumed_availability",v3.at("assumed_availability")},{"measured_day_publication",nullptr},
         {"lag_domestic_sessions",1},{"shifted",lagged.at("shifted")},{"missing_return","empty"},
         {"preperiod_anchor",false},{"refit_weekly",true}};
    auto source=[&](string name){
        auto& src=v3.at("parents").at(name);
        const auto root=data/"extra/v1"/name;
        const auto issuer=strict_json(original(root/"manifest.json",src.at("manifest_sha256").get<string>()));
        if(issuer.at("sha256").at("returns.csv")!=src.at("returns_sha256"))throw runtime_error("parent");
        m["sources"][name]={{"order",src.at("order")},{"manifest_sha256",src.at("manifest_sha256")},
                            {"returns_sha256",src.at("returns_sha256")}};
        return istringstream(original(root/"returns.csv",src.at("returns_sha256").get<string>()));
    };
    auto price=source("price"),bonds=source("bond");
    ostringstream p8,p12,l12,clock,bclock;
    string a,b;
    if(!getline(price,a)||!getline(bonds,b)||a!="date,"+m["sources"]["price"]["order"].get<string>()
       ||b!="date,"+m["sources"]["bond"]["order"].get<string>())throw runtime_error("order");
    p8<<a<<"\n";p12<<a<<b.substr(4)<<"\n";l12<<a<<b.substr(4)<<"\n";
    clock<<"date,prior_date,split,end_bj,visible_proxy_bj,end_utc_s,visible_proxy_utc_s,published_at,measured_received_at,status\n";
    bclock<<"date,prior_date,split,visible_proxy_bj,bond_from,bond_to,bond_end_proxy_bj,bond_published_at,measured_received_at,status\n";
    auto tag=[](string s){return s.substr(0,4)+s.substr(5,2)+s.substr(8,2);};
    string older,previous,duration=",,,,";
    map<string,int> counts;
    while(getline(price,a)){
        if(!getline(bonds,b)||a.substr(0,10)!=b.substr(0,10))throw runtime_error("parent mismatch");
        const auto d=a.substr(0,10);
        if(d<"2022-01-01")continue;
        if(d>"2024-12-31"||d<=previous||(previous.empty()&&d!="2022-01-04"))throw runtime_error("date");
        const auto bucket=d<"2023"?"warmup":d<"2024"?"calibration":"test";
        ++counts[bucket];
        if(split(a,',').size()!=9||split(b,',').size()!=5)throw runtime_error("width");
        if(previous.empty()){a=d+string(8,',');b=d+string(4,',');}
        p8<<a<<"\n";p12<<a<<b.substr(10)<<"\n";l12<<a<<duration<<"\n";
        auto close=idx::utc(d,"15:00","Asia/Shanghai");
        clock<<d<<','<<previous<<','<<bucket<<','<<tag(d)<<"150000,"<<tag(d)<<"150500,"
             <<close<<','<<close+300<<",,,"<<(previous.empty()?"no_prior":"scenario_only")<<"\n";
        bclock<<d<<','<<previous<<','<<bucket<<','<<tag(d)<<"150500,"<<older<<','<<previous<<','
              <<(previous.empty()?"":tag(previous)+"150000")<<",,,"
              <<(older.empty()?"no_prior_return":"scenario_only")<<"\n";
        duration=b.substr(10);
        older=previous;previous=d;
        if(d=="2024-12-31")break;
    }
    if(counts["warmup"]!=242||counts["calibration"]!=242||counts["test"]!=242||previous!="2024-12-31")
        throw runtime_error("calendar");
    if(!fs::create_directory(stage))throw runtime_error("stage");
    auto save=[&](string key,const string& body){
        ofstream file(stage/key,ios::binary);file<<body;file.close();
        if(!file)throw runtime_error("write");
        return sha256(body);
    };
    auto emit=[&](string k,const ostringstream& x){m["sha256"][k]=save(k,x.str());};
    emit("price8.csv",p8);emit("price12.csv",p12);emit("price12_lagBond1.csv",l12);
    emit("clock.csv",clock);emit("bond_clock.csv",bclock);
    m["calendar_counts"]=counts;
    m["freeze_ms"]=chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    m["freeze_bj"]=iso_time(m["freeze_ms"].get<int64_t>()/1000);
    auto digest=save("manifest.json",m.dump(2)+"\n");
    save("manifest.sha256",digest+"  manifest.json\n");
    fs::rename(stage,out);
    cout<<m.at("freeze_bj")<<' '<<digest<<'\n'<<m.at("sha256").dump(2)<<'\n';
}catch(const exception& e){cerr<<e.what()<<'\n';return 1;}
