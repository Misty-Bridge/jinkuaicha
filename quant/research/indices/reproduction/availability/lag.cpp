#include "study_pin.hpp"
// V3 predeclared clock sensitivity. Do not infer deltas from estimated portfolios.
#include "jkc/ingest/source.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

namespace fs=std::filesystem;
using namespace std;
using namespace jkc::ingest;
using J=nlohmann::json;

constexpr string_view header="date,sh000300,sh000016,sh000905,sh000852,sz399006,sh000928,sh000932,sh000933,sh000012,sh000013,sh000022,sh000061";

string load_parent(const fs::path& p,string_view digest){
    if(!fs::is_regular_file(p)||fs::file_size(p)>1024*1024)throw runtime_error("missing or invalid parent");
    ifstream in(p,ios::binary);
    string body((istreambuf_iterator<char>(in)),{});
    if(!in||sha256(body)!=digest)throw runtime_error("parent digest mismatch");
    return body;
}

int main(int argc,char** argv)try{
    if(argc!=3)throw invalid_argument("usage: index_lag_bonds EARLY-V3 NEW-DIR");
    fs::path input=argv[1],output=argv[2],stage=output.string()+".staging";
    if(fs::exists(output)||fs::exists(stage))throw runtime_error("existing archive");
    const string parent_hash=study_pin("prior_manifest");
    const J root=strict_json(load_parent(input/"manifest.json",parent_hash));
    auto read=[&](string key){return load_parent(input/key,root.at("sha256").at(key).get<string>());};
    istringstream panel(read("price12.csv")),clock(read("clock.csv"));
    string line,stamp;
    if(!getline(panel,line)||line!=header||!getline(clock,stamp))throw runtime_error("bad header");
    ostringstream result,timing;
    result<<header<<"\n";
    timing<<"date,prior_date,split,visible_proxy_bj,bond_from,bond_to,bond_end_proxy_bj,"
          <<"bond_published_at,measured_received_at,status\n";
    string older,prior,prior_bonds=",,,,";
    int rows=0;
    while(getline(panel,line)){
        if(!getline(clock,stamp))throw runtime_error("missing clock");
        const auto c=split(stamp,','),r=split(line,',');
        if(c.size()!=10||r.size()!=13||r[0]!=c[0]||prior!=c[1]||!(prior<r[0]))
            throw runtime_error("date or shape mismatch");
        // Byte-preserving copy. Do not recompute, round, shift labels or add interest.
        const auto end=line.find(',',0);
        auto cut=end;
        for(int i=1;i<=8;++i)cut=line.find(',',cut+1);
        if(cut==string::npos)throw runtime_error("column count");
        result<<line.substr(0,cut)<<prior_bonds<<'\n';
        timing<<r[0]<<','<<prior<<','<<c[2]<<','<<c[4]<<','<<older<<','<<prior<<',';
        if(!prior.empty())timing<<prior.substr(0,4)<<prior.substr(5,2)<<prior.substr(8,2)<<"150000";
        timing<<",,,"<<(older.empty()?"no_prior_return":"scenario_only")<<'\n';
        older=prior;prior=r[0];prior_bonds=line.substr(cut);
        ++rows;
    }
    if(getline(clock,stamp)||prior!="2023-12-29"||rows!=1457)throw runtime_error("row mismatch");
    J m={{"version","ml10.early.v3.lagBond1.1"},{"evidence","scenario"},{"formal_eligible",false},
         {"label_inputs",false},{"unit",root.at("unit")},{"decision_zone",root.at("decision_zone")},
         {"parent_manifest_sha256",parent_hash},{"parent_returns_sha256",root.at("sha256").at("price12.csv")},
         {"clock_sha256",root.at("sha256").at("clock.csv")},{"calendar_counts",root.at("calendar_counts")},
         {"calendar","early-v3/clock.csv"},{"rows",rows},{"complete_rows",rows-2},
         {"shifted",{"sh000012","sh000013","sh000022","sh000061"}},
         {"lag_domestic_sessions",1},{"scope","every training and evaluation row; refit weekly"},
         {"unit_adjustment",false},{"missing_return","empty"},{"pricing_clock","daily attribution only"},
         {"assumed_availability",root.at("assumed_availability")},{"measured_day_publication",nullptr}};
    if(!fs::create_directory(stage))throw runtime_error("stage");
    auto emit=[&](const string& file,const string& body){
        ofstream out(stage/file,ios::binary);out<<body;out.close();
        if(!out)throw runtime_error("failed to write");
        return sha256(body);
    };
    m["sha256"]["price12_lagBond1.csv"]=emit("price12_lagBond1.csv",result.str());
    m["sha256"]["bond_clock.csv"]=emit("bond_clock.csv",timing.str());
    m["freeze_ms"]=chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    m["freeze_bj"]=iso_time(m["freeze_ms"].get<int64_t>()/1000);
    auto hash=emit("manifest.json",m.dump(2)+"\n");
    emit("manifest.sha256",hash+"  manifest.json\n");
    fs::rename(stage,output);
    cout<<m["freeze_bj"]<<' '<<hash<<'\n'<<m.at("sha256").dump(2)<<'\n';
}catch(const exception& e){cerr<<e.what()<<"\n";return 1;}
