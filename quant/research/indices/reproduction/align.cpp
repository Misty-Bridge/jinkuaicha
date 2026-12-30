#include "cross.hpp"
#include "index.hpp"
#include "jkc/ingest/source.hpp"

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>

using namespace std;
namespace fs=std::filesystem;
using namespace idx::cross;
using namespace jkc::ingest;
using J=nlohmann::json;
using TableMap=map<string,map<string,double>>;

struct Archive{
    fs::path root;
    fs::path stage;
    J manifest={{"version","ml10.alignment.v1"},{"evidence","scenario"},{"formal_eligible",false},
                {"received_ms",nullptr},{"calendar","SSE/HKEX/NYSE/H10 2024-2026"},
                {"valuation","15:05 Asia/Shanghai"},{"fx_lag_calendar_days",10},
                {"overseas_close_buffer_s",300},{"partition","within_family_training_only"},
                {"source","archived files, not as-published vintages"}};
    string source(const string& file){
        auto p=root/file;
        if(!fs::is_regular_file(p)||fs::file_size(p)>16000000)throw runtime_error("panel file");
        ifstream f(p,ios::binary);
        string raw((istreambuf_iterator<char>(f)),{});
        if(raw.size()!=fs::file_size(p))throw runtime_error("truncated input");
        manifest["input_sha256"][file]=sha256(raw);
        return raw;
    }
    template<class F> void rows(const string& file,F accept){
        string data=source(file),line;
        istringstream in(data);
        size_t n=0,width=0;
        while(getline(in,line)){
            if(line.ends_with('\r'))line.pop_back();
            auto v=split(line,',');
            if(!n)width=v.size();
            if(v.size()!=width||width<2)throw runtime_error("csv width");
            accept(n++,v);
        }
        if(n<2)throw runtime_error("empty table");
    }
    void write(const string& name,const ostringstream& out){
        auto s=out.str();
        ofstream f(stage/name,ios::binary);
        f<<s;f.close();
        if(!f)throw runtime_error("write");
        manifest["output_sha256"][name]=sha256(s);
    }
    void process();
};
struct Panel{
    TableMap levels;
    vector<string> ids,dates;
    Panel(Archive& a,const string& name,bool is_return=false){
        a.rows(name,[&](size_t n,const auto& v){
            if(n==0){
                if(v[0]!="date")throw runtime_error("header");
                set<string> unique;
                for(size_t i=1;i<v.size();i++){
                    if(v[i].empty()||!unique.emplace(v[i]).second)throw runtime_error("id");
                    ids.emplace_back(v[i]);
                }
                return;
            }
            if(!iso_day(v[0])||(!dates.empty()&&v[0]<=dates.back()))throw runtime_error("day");
            dates.emplace_back(v[0]);
            auto& dest=levels[dates.back()];
            for(size_t i=1;i<v.size();i++){
                if(v[i].empty())continue;
                string s(v[i]);
                size_t pos=0;double value=stod(s,&pos);
                if(!isfinite(value)||pos!=s.size()||value<=(is_return?-1:0))throw runtime_error("value");
                dest.emplace(ids[i-1],value);
            }
        });
    }
    optional<double> get(const string& d,const string& id)const{
        auto row=levels.find(d);
        if(row==levels.end())return {};
        auto it=row->second.find(id);
        if(it==row->second.end())return {};
        return it->second;
    }
};
static string clock_bj(Epoch epoch){
    return iso_time(epoch);
}
static void cell(ostringstream& out,const optional<double>& value){
    out<<",";
    if(value)out<<*value;
}
static optional<double> growth(optional<double> x,optional<double> b){
    if(!x||!b)return {};
    return *x / *b - 1;
}
void Archive::process(){
    Panel cn(*this,"full/returns.csv",true),product(*this,"commodity/v1/returns.csv",true);
    Panel outside(*this,"full/external.csv");
    if(cn.dates!=product.dates)throw runtime_error("grid");
    idx::Groups group;
    rows("full/catalog.csv",[&](size_t n,const auto& r){
        if(n&&!group.emplace(string(r[0]),string(r[1])).second)throw runtime_error("duplicate catalog entry");
    });
    auto first=idx::civil_day(cn.dates.front());
    auto last=idx::civil_day(cn.dates.back());
    size_t grid=0;
    for(auto d=first;d<=last;d+=days{1}){
        if(idx::cn_session(d).value()&&cn.dates.at(grid++)!=date(d))throw runtime_error("calendar mismatch");
    }
    if(grid!=cn.dates.size())throw runtime_error("unmatched dates");
    const vector<pair<string,Venue>> foreign_ids={{"SP500",Venue::US},{"NASDAQCOM",Venue::US},{"hkHSI",Venue::HK}};
    ostringstream cross,local,cny_returns,all,selection;
    for(auto* out:{&cross,&local,&cny_returns,&all})*out<<setprecision(17);
    cross<<"valuation_day,decision_bj,id,local_session,local_day,local_event_bj,level_proxy_bj,local_level,fx_day,fix_bj,weekly_proxy_bj,fx_proxy_bj,DEXCHUS,DEXHKUS,cny_level,status\n";
    local<<"date";cny_returns<<"date";all<<"date";
    for(auto& id:cn.ids)all<<","<<id;
    for(auto& id:product.ids)all<<","<<id;
    for(auto& [id,market]:foreign_ids){
        all<<","<<id<<"_CNY10";
        local<<","<<id;
        cny_returns<<","<<id<<"_CNY10";
    }
    set<string> local_dates;
    map<string,optional<double>> prior_local,prior_cny;
    map<string,string> prior_session;
    map<string,size_t> missing,unchanged_session;
    idx::Panel training;
    for(auto& d:cn.dates){
        if(d>"2026-12-25")break;
        auto day=idx::civil_day(d);
        auto decision=idx::utc(d,"15:05","Asia/Shanghai");
        auto fx=latest(Venue::H10,day);
        auto usd=outside.get(date(fx.day),"DEXCHUS"),hkd=outside.get(date(fx.day),"DEXHKUS");
        local<<"\n"<<d;cny_returns<<"\n"<<d;all<<"\n"<<d;
        for(auto& id:cn.ids){
            auto x=cn.get(d,id);
            cell(all,x);
            training[id].push_back(x.value_or(numeric_limits<double>::quiet_NaN()));
        }
        for(auto& id:product.ids)cell(all,product.get(d,id));
        for(auto& [id,market]:foreign_ids){
            auto source=latest(market,day);
            auto key=date(source.day);
            auto px=outside.get(key,id);
            auto unit=market==Venue::HK?hkd:optional<double>{1};
            optional<double> value;
            string status;
            if(!px)status="missing_market";
            else if(!usd||!unit)status="missing_fx";
            else{
                value=idx::cny(*px,*usd,*unit);
                status="ok";
            }
            if(value&&prior_session[id]==key)++unchanged_session[id];
            if(!value)++missing[id];
            cross<<d<<","<<clock_bj(decision)<<","<<id<<","<<state_label(source.state)
                 <<","<<key<<","<<clock_bj(source.event)<<","<<clock_bj(source.eligible_proxy);
            cell(cross,px);
            cross<<","<<date(fx.day)<<","<<clock_bj(fx.event)<<","<<clock_bj(fx.public_proxy)
                 <<","<<clock_bj(fx.eligible_proxy);
            cell(cross,usd);cell(cross,market==Venue::HK?hkd:optional<double>{});cell(cross,value);
            cross<<","<<status<<"\n";
            cell(local,growth(px,prior_local[id]));
            auto x=growth(value,prior_cny[id]);
            cell(cny_returns,x);cell(all,x);
            // Changing an expected observation to missing invalidates BOTH
            // adjacent daily returns. Only a scheduled closure can repeat it.
            prior_local[id]=px;prior_cny[id]=value;prior_session[id]=key;
        }
    }
    all<<"\n";local<<"\n";cny_returns<<"\n";
    manifest["unavailable_levels"]=missing;manifest["same_foreign_session"]=unchanged_session;
    manifest["domestic_columns"]=cn.ids.size();
    manifest["commodity_columns"]=product.ids.size();
    manifest["external_columns"]=foreign_ids.size();
    manifest["through"]="2026-12-25";
    selection<<"cutoff,first_return,id,cluster,duplicate,keep,status\n";
    const size_t count=126,cap=96;
    auto it=find(cn.dates.begin(),cn.dates.end(),"2024-11-29");
    if(it==cn.dates.end())throw runtime_error("selection cutoff");
    size_t end=size_t(it-cn.dates.begin())+1;
    if(end<count+1)throw runtime_error("selection window");
    auto mapping=idx::select(training,group,end-count,end,cap);
    for(auto& id:cn.ids){
        selection<<*it<<","<<cn.dates.at(end-count)<<","<<id<<",";
        if(!mapping.contains(id))selection<<",,0,incomplete_or_constant\n";
        else {
            auto& m=mapping.at(id);
            selection<<m.cluster<<","<<m.duplicate<<","<<m.keep<<","
                     <<(m.keep?"kept":m.duplicate==id?"cap":"duplicate")<<"\n";
        }
    }
    write("all_returns.csv",all);write("local_returns.csv",local);
    write("cny_returns.csv",cny_returns);write("asof.csv",cross);write("selection.csv",selection);
    ofstream f(stage/"manifest.json",ios::binary);
    f<<manifest.dump(2)<<"\n";f.close();if(!f)throw runtime_error("manifest");
}
int main(int argc,char**argv)try{
    if(argc!=3)return 2;
    fs::path output=argv[2];
    Archive archive{fs::path(argv[1]),fs::path(output.string()+".building")};
    if(fs::exists(output)||!fs::create_directory(archive.stage))throw runtime_error("new directory required");
    archive.process();
    fs::rename(archive.stage,output);
    cout<<"alignment OK\n";
}catch(const exception& e){cerr<<e.what()<<"\n";return 1;}
