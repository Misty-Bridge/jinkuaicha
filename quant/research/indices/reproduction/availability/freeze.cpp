#include "study_pin.hpp"
#include "jkc/ingest/source.hpp"
#include "../zones.hpp"
#include <array>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>

namespace fs=std::filesystem;
using namespace std;
using namespace jkc::ingest;
using J=nlohmann::json;

struct Parent {string dir,header,sha,manifest;};
string load(const fs::path& p,const string& sha){
    if(!fs::is_regular_file(p)||fs::file_size(p)>2*1024*1024)throw runtime_error("source");
    ifstream in(p,ios::binary);
    string body((istreambuf_iterator<char>(in)),{});
    if(sha256(body)!=sha)throw runtime_error("archived inputs do not match locked hashes");
    return body;
}
void save(const fs::path& p,const string& data){
    ofstream file(p,ios::binary);file<<data;file.close();if(!file)throw runtime_error("write");
}
int main(int argc,char**argv)try{
    if(argc!=3)return 2;
    fs::path root=argv[1],out=argv[2],stage=out.string()+".staging";
    if(fs::exists(out)||fs::exists(stage))throw runtime_error("existing freeze");
    const array<Parent,3> frozen{{
    {"price","sh000300,sh000016,sh000905,sh000852,sz399006,sh000928,sh000932,sh000933",
     study_pin("price_returns"),
     study_pin("price_manifest")},
    {"total","csiH00300,csiH00016,csiH00905,csiH00852,cni399606,csiH00928,csiH00932,csiH00933",
     study_pin("total_returns"),
     study_pin("total_manifest")},
    {"bond","sh000012,sh000013,sh000022,sh000061",
     study_pin("bond_returns"),
     study_pin("bond_manifest")}
}};
    array<istringstream,3> files;
    J m={{"version","ml10.early.v3.1"},{"source_panel","extra/v1"},
         {"evidence","scenario"},{"formal_eligible",false},{"label_inputs",false},
         {"decision_zone","Asia/Shanghai"},{"pricing_clock","15:00:00 daily attribution only"},
         {"assumed_availability","15:05:00 scenario only"},{"measured_day_publication",nullptr},
         {"primary","price12.csv"},{"comparators",{"price8.csv","total8.csv"}},
         {"unit","arithmetic return in decimal units, CNY"},{"missing_return","empty"},
         {"plotted_prior_history",false}};
    for(size_t i=0;i<files.size();++i){
        auto& v=frozen[i];
        auto source=strict_json(load(root/v.dir/"manifest.json",v.manifest));
        if(source.at("evidence")!="retrospective"||source.at("sha256").at("returns.csv")!=v.sha)
            throw runtime_error("parent manifest");
        files[i].str(load(root/v.dir/"returns.csv",v.sha));
        string s;
        if(!getline(files[i],s)||s!="date,"+v.header)throw runtime_error("panel order");
        m["parents"][v.dir]={{"returns_sha256",v.sha},{"manifest_sha256",v.manifest},
                            {"order",v.header},{"per_file_metadata",source.at("series")}};
    }
    ostringstream twelve,eight,total,clock;
    twelve<<"date,"<<frozen[0].header<<","<<frozen[2].header<<"\n";
    eight<<"date,"<<frozen[0].header<<"\n";
    total<<"date,"<<frozen[1].header<<"\n";
    clock<<"date,prior_date,split,end_bj,visible_proxy_bj,end_utc_s,visible_proxy_utc_s,published_at,measured_received_at,status\n";
    string prev;
    map<string,size_t> counts;
    for(;;){
        array<string,3> lines;
        for(size_t j=0;j<3;j++){
            if(!getline(files[j],lines[j]))throw runtime_error("unexpected end");
            auto fields=split(lines[j],',');
            if(fields.size()!=(j==2?5:9)||!iso_day(fields.at(0))||
               fields[0]!=string_view(lines[0]).substr(0,10))throw runtime_error("dates");
            for(size_t k=1;k<fields.size();++k){
                if(prev.empty()){if(!fields[k].empty())throw runtime_error("first return");continue;}
                size_t used=0;
                double x=stod(string(fields[k]),&used);
                if(used!=fields[k].size()||!isfinite(x)||x<=-1)throw runtime_error("invalid return");
            }
        }
        string d=lines[0].substr(0,10);
        if((prev.empty()&&d!="2018-01-02")||d<=prev||d>"2023-12-29")throw runtime_error("period");
        string split=d<"2019-01-01"?"warmup":d<"2021-01-01"?"calibration":"test";
        ++counts[split];
        twelve<<lines[0]<<lines[2].substr(10)<<"\n";
        eight<<lines[0]<<"\n";
        total<<lines[1]<<"\n";
        string ymd=d.substr(0,4)+d.substr(5,2)+d.substr(8,2);
        auto end=idx::utc(d,"15:00","Asia/Shanghai");
        clock<<d<<","<<prev<<","<<split<<","<<ymd<<"150000,"<<ymd<<"150500,"
             <<end<<","<<(end+300)<<",,,"<<(prev.empty()?"no_prior":"scenario_only")<<"\n";
        prev=d;
        if(d=="2023-12-29")break;
    }
    if(!fs::create_directory(stage))throw runtime_error("stage");
    auto emit=[&](string name,const ostringstream& s){
        save(stage/name,s.str());m["sha256"][name]=sha256(s.str());
    };
    emit("price12.csv",twelve);emit("price8.csv",eight);emit("total8.csv",total);emit("clock.csv",clock);
    m["calendar_counts"]=counts;
    m["freeze_ms"]=chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    m["freeze_bj"]=iso_time(m["freeze_ms"].get<int64_t>()/1000);
    string manifest=m.dump(2)+"\n";
    save(stage/"manifest.json",manifest);
    save(stage/"manifest.sha256",sha256(manifest)+"  manifest.json\n");
    fs::rename(stage,out);
    cout<<m.at("freeze_bj")<<" "<<sha256(manifest)<<" "<<m.at("calendar_counts")<<"\n"<<m.at("sha256").dump(2)<<"\n";
}catch(const exception& e){cerr<<e.what()<<"\n";return 1;}
