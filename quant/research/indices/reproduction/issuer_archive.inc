#include "cn_calendar.hpp"
#include "zones.hpp"
#include <iomanip>
#include <sstream>
#include <vector>

// The public download APIs sometimes return "observations" on exchange
// holidays, including Jan 1 with the next trading day's identical values.
// Calendar first; never treat a duplicate value as evidence of a holiday.
bool official_session(chrono::sys_days d) {
    using namespace chrono;
    if (auto current=idx::cn_session(d)) return *current;
    int y=int(year_month_day(d).year());
    if(y<2018||y>2023)throw runtime_error("calendar coverage");
    if(weekday(d).iso_encoding()>5)return false;
    auto ymd=year_month_day(d);
    int date=y*10000+int(unsigned(ymd.month())*100+unsigned(ymd.day()));
    static constexpr pair<int,int> closed[]={
        {20180101,20180101},{20180215,20180221},{20180405,20180407},{20180429,20180501},
        {20180616,20180618},{20180922,20180924},{20181001,20181007},
        {20181230,20190101},{20190204,20190210},{20190405,20190407},{20190501,20190504},
        {20190607,20190609},{20190913,20190915},{20191001,20191007},
        {20200101,20200101},{20200124,20200202},{20200404,20200406},{20200501,20200505},
        {20200625,20200627},{20201001,20201008},
        {20210101,20210103},{20210211,20210217},{20210403,20210405},{20210501,20210505},
        {20210612,20210614},{20210919,20210921},{20211001,20211007},
        {20220101,20220103},{20220131,20220206},{20220403,20220405},{20220430,20220504},
        {20220603,20220605},{20220910,20220912},{20221001,20221007},
        {20221231,20230102},{20230121,20230127},{20230405,20230405},{20230429,20230503},
        {20230622,20230624},{20230929,20231006}
    };
    for(auto [a,b]:closed)if(date>=a&&date<=b)return false;
    return true;
}
using Calendar=vector<string>;
Calendar exchange_grid(){
    using namespace chrono;
    Calendar grid;
    for(auto d=idx::civil_day("2018-01-01");d<=idx::civil_day("2026-12-25");d+=days{1}){
        if(!official_session(d))continue;
        auto v=year_month_day(d);
        auto two=[](unsigned n){return to_string(100+n).substr(1);};
        grid.push_back(to_string(int(v.year()))+"-"+two(unsigned(v.month()))+"-"+two(unsigned(v.day())));
    }
    return grid;
}
string canonical(const Instrument& i){
    if(i.kind=="total")return (i.cni()?"cni":"csi")+i.code;
    return i.id;
}
void panel(const fs::path& root,const fs::path& out,const Calendar& dates,const string& kind){
    auto ids=requested(kind);
    ostringstream levels,returns,catalog,excluded;
    levels<<"date";returns<<"date"<<setprecision(17);
    catalog<<"id,group,name,paired_price_id,provider_code,basis\n";
    excluded<<"id,date,reason\n";
    J m={{"version","ml10.issuer.v1"},{"evidence","retrospective"},{"formal_eligible",false},
         {"zone","Asia/Shanghai"},{"currency","CNY"},{"unit","index_points"},
         {"calendar","cn-2018-2026-r1"},{"from",dates.front()},{"to",dates.back()},
         {"observations",dates.size()},{"series",J::array()},{"published_at",nullptr}};
    map<string,map<string,J>> all;
    for(auto&i:ids){
        auto id=canonical(i);
        string body=readfile(root/(i.stem()+".json"));
        auto doc=J::parse(body);
        auto& rows=observations(i,doc);
        if(!rows.is_array()||rows.empty())throw runtime_error("empty panel");
        string name=i.cni()?doc.at("data").at("indexName").get<string>():rows.at(0).at("indexNameCnAll").get<string>();
        bool is_total=i.cni()?name=="创业板R":name.find("全收益")!=string::npos;
        if((kind=="total")!=is_total||name.find_first_of(",\n\r")!=string::npos)throw runtime_error("return basis");
        string group=(kind=="bond")?"bond":(i.id=="sh000928"||i.id=="sh000932"||i.id=="sh000933")?"industry":"broad";
        string basis=kind=="bond"?"official_bond_level":kind;
        catalog<<id<<","<<group<<","<<name<<","<<i.id<<","<<i.code<<","<<basis<<"\n";
        levels<<","<<id;returns<<","<<id;
        auto& table=all[id];
        size_t closed=0,tail=0;
        for(auto& r:rows){
            if(!i.cni()&&(r.at("indexCode")!=i.code||r.at("indexNameCnAll")!=name))throw runtime_error("code or name drift");
            auto d=i.cni()?r.at(0).get<string>():r.at("tradeDate").get<string>();
            if(!i.cni()){
                if(d.size()!=8)throw runtime_error("bad date");
                d.insert(6,"-");d.insert(4,"-");
            }
            auto date=idx::civil_day(d);
            if(d<"2018-01-01"||d>"2026-12-29")throw runtime_error("unexpected range");
            if(!official_session(date)){
                excluded<<id<<","<<d<<",closed\n";++closed;continue;
            }
            if(d>dates.back()){
                excluded<<id<<","<<d<<",post_cutoff\n";++tail;continue;
            }
            auto& level=i.cni()?r.at(5):r.at("close");
            if(!level.is_number()||!(level.get<double>()>0)||!table.emplace(d,level).second)
                throw runtime_error("price or duplicate");
        }
        auto logpath=root/(i.stem()+".receipt.json");
        J received=nullptr;
        if(fs::exists(logpath)){
            auto log=J::parse(readfile(logpath));
            if(log.at("id")!=i.id||log.at("url")!=i.url()||log.at("source_code")!=i.code||
               log.at("input_sha256")!=sha256(body)||log.at("received_ms")<log.at("started_ms"))
                throw runtime_error("input provenance");
            received=log.at("received_ms");
        }
        m["series"].push_back({{"id",id},{"name",name},{"basis",basis},{"source",i.url()},
            {"source_code",i.code},{"paired_price_id",i.id},{"received_ms",received},
            {"input_sha256",sha256(body)},{"raw",rows.size()},{"closed",closed},{"tail",tail},
            {"missing",dates.size()-table.size()}});
    }
    string prior;
    for(auto& date:dates){
        levels<<"\n"<<date;returns<<"\n"<<date;
        for(auto&i:ids){
            auto& table=all.at(canonical(i));
            levels<<",";returns<<",";
            if(!table.contains(date))continue;
            levels<<table.at(date).dump();
            if(table.contains(prior))returns<<table.at(date).get<double>()/table.at(prior).get<double>()-1;
        }
        prior=date;
    }
    levels<<"\n";returns<<"\n";
    fs::create_directory(out);
    auto save=[&](const string& file,const ostringstream& s){
        createfile(out/file,s.str());m["sha256"][file]=sha256(s.str());
    };
    save("levels.csv",levels);save("returns.csv",returns);save("catalog.csv",catalog);save("excluded.csv",excluded);
    createfile(out/"manifest.json",m.dump(2)+"\n");
    cout<<kind<<" "<<dates.size()<<"x"<<ids.size()<<endl;
}
void assemble(const fs::path& root,const fs::path& out){
    auto dates=exchange_grid();
    fs::path stage=out.string()+".building";
    if(fs::exists(out)||!fs::create_directory(stage))throw runtime_error("new revision required");
    for(auto name:{"price","total","bond"})panel(root,stage/name,dates,name);
    fs::rename(stage,out);
}
