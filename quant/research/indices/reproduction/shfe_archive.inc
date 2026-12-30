// Local, noncommercial historical research only. Reproducible assembly:
// SHFE's public history row[4] is CLOSEPRICE and row[8] is SETTLEMENTPRICE.
// Evaluate both against independent daily fields, never infer a missing close.
#include "cn_calendar.hpp"
#include "zones.hpp"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <sstream>

struct CommodityBar {
    string close;
    string settlement;
};
using SeriesMap=map<string,map<string,CommodityBar>>;
string iso(string d){
    if(d.size()!=8)throw runtime_error("date width");
    d.insert(6,"-"); d.insert(4,"-");
    if(!jkc::ingest::iso_day(d))throw runtime_error("date");
    return d;
}
string point(const J& v){
    auto s=v.get<string>();
    if(s.empty()||s.size()>20||s.find_first_not_of("0123456789.")!=string::npos||
       s.find('.')!=s.rfind('.')||s[0]=='.'||s.back()=='.'||!(stod(s)>0))
        throw runtime_error("point");
    return s;
}
vector<string> grid(const string& csv){
    using namespace std::chrono;
    istringstream in(csv);
    string line;
    if(!getline(in,line)||!line.starts_with("date,"))throw runtime_error("grid header");
    vector<string> dates;
    sys_days cursor;
    while(getline(in,line)){
        auto d=line.substr(0,line.find(','));
        if(!jkc::ingest::iso_day(d))throw runtime_error("grid day");
        auto now=idx::civil_day(d);
        
        if(!idx::cn_session(now).value_or(false))throw runtime_error("non-session");
        if(!dates.empty()){
            do{cursor+=days{1};}while(cursor<now&&!idx::cn_session(cursor).value_or(true));
            if(cursor!=now)throw runtime_error("grid step");
        }
        cursor=now;
        dates.push_back(d);
    }
    if(dates.size()<2)throw runtime_error("short grid");
    return dates;
}
void build(const fs::path& root,const fs::path& gridpath,const fs::path& out){
    if(fs::exists(out))throw runtime_error("revision exists");
    auto daybytes=bytes(root/"official-day.dat");
    const auto ref=J::parse(daybytes).at("ci_data");
    string checkdate=iso(ref.at("tradingday").get<string>());
    map<string,J> control;
    for(auto& v:ref.at("data")){
        if(v.at("TRADINGDAY")!=checkdate||!control.emplace(v.at("INDEXENNAME").get<string>(),v).second)
            throw runtime_error("official-day identity");
    }
    auto gridbytes=bytes(gridpath);
    auto dates=grid(gridbytes);
    J manifest={{"version","ml10.shfe.v1"},{"evidence","retrospective"},{"formal_eligible",false},
        {"source","https://www.shfe.com.cn/services/indexopt/market/"},{"currency","CNY"},
        {"unit","index_points"},{"clock","Asia/Shanghai"},{"calendar",idx::calendar_id},
        {"grid_sha256",sha256(gridbytes)},{"grid_size",dates.size()},
        {"control_day",checkdate},{"control_sha256",sha256(daybytes)},
        {"availability_per_day",nullptr},{"series",J::array()}};
    SeriesMap panel;
    ostringstream all,levels,settle,returns,cat;
    all<<"id,date,close,settlement\n";
    cat<<"id,group,name,basis,short_id\n";
    levels<<"date";settle<<"date";returns<<"date"<<setprecision(17);
    for(auto&[id,tag]:series){
        auto raw=bytes(root/(id+".dat"));
        J x=checked(id,raw);
        string name=x.at("index_name");
        if(name.find_first_of("\r\n,")!=string::npos)throw runtime_error("index name");
        string date=iso(x.at("report_date").get<string>());
        auto& series_values=panel[id];
        string prev,prior_close,prior_settle;
        for(auto& r:x.at("data")){
            if(!r.is_array()||r.size()!=9)throw runtime_error("layout");
            auto d=iso(r.at(0).get<string>());
            if(d<=prev||d>date)throw runtime_error("chronology");
            auto c=point(r.at(4)),s=point(r.at(8));
            if(!prev.empty()&&(r.at(6)!=prior_close||r.at(5)!=prior_settle))
                throw runtime_error("broken previous close or settlement");
            series_values.emplace(d,CommodityBar{c,s});
            all<<id<<","<<d<<","<<c<<","<<s<<"\n";
            prev=d;prior_close=c;prior_settle=s;
        }
        const auto& control_bar=series_values.at(checkdate);
        auto& record=control.at(id);
        if(record.at("CLOSEPRICE")!=control_bar.close||record.at("SETTLEMENTPRICE")!=control_bar.settlement)
            throw runtime_error("control discrepancy");
        J received=nullptr;
        if(fs::exists(root/(id+".json"))){
            J log=J::parse(bytes(root/(id+".json")));
            if(log.at("id")!=id||log.at("source")!=remote(id)||log.at("input_sha256")!=sha256(raw)||
               log.at("received_ms")<log.at("started_ms"))throw runtime_error("source receipt mismatch");
            received=log.at("received_ms");
        }
        string basis=tag.ends_with("EI")?"excess_return":"futures_price";
        if((name.find("超额收益")!=string::npos)!=(basis=="excess_return"))
            throw runtime_error("basis mismatch");
        cat<<id<<",commodity,"<<name<<","<<basis<<","<<tag<<"\n";
        manifest["series"].push_back({{"id",id},{"remote",remote(id)},{"symbol",tag},{"basis",basis},
            {"points",series_values.size()},{"first",series_values.begin()->first},{"last",prev},
            {"source_version",x.at("version_number")},{"source_updated",x.at("update_date")},
            {"source_report_date",date},{"received_ms",received},{"input_sha256",sha256(raw)}});
        levels<<","<<id; settle<<","<<id; returns<<","<<id;
    }
    size_t missing=0;
    string previous;
    for(auto& date:dates){
        levels<<"\n"<<date;settle<<"\n"<<date;returns<<"\n"<<date;
        for(auto& [id,series_values]:panel){
            levels<<",";settle<<",";returns<<",";
            if(!series_values.contains(date)){++missing;continue;}
            auto& bar=series_values.at(date);
            levels<<bar.close;settle<<bar.settlement;
            if(series_values.contains(previous))returns<<stod(bar.close)/stod(series_values.at(previous).close)-1;
        }
        previous=date;
    }
    levels<<"\n";settle<<"\n";returns<<"\n";
    manifest["grid_missing_cells"]=missing;
    fs::path stage=out.string()+".building";
    if(!fs::create_directory(stage))throw runtime_error("existing stage");
    auto retain=[&](string name,const ostringstream& s){
        create(stage/name,s.str());manifest["sha256"][name]=sha256(s.str());
    };
    retain("levels.csv",levels);retain("returns.csv",returns);retain("catalog.csv",cat);
    retain("settlement.csv",settle);retain("all_dates.csv",all);
    create(stage/"manifest.json",manifest.dump(2)+"\n");
    fs::rename(stage,out);
    cout<<"independent daily checks "<<series.size()<<" grid "<<dates.size()<<" missing "<<missing<<"\n";
}
