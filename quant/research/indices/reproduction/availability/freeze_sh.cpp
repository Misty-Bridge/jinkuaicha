#include "study_pin.hpp"
// Shanghai-only supplementary inputs. Day labels, prices, and revisions are
// kept separate. The calendar is predeclared, not derived from surviving funds.
#include "jkc/ingest/source.hpp"
#include "../zones.hpp"
#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

using namespace std;
using namespace jkc::ingest;
namespace fs=std::filesystem;
using J=nlohmann::json;
using Levels=array<string,12>;
using LevelMap=map<string,Levels>;

static string read(const fs::path& p,string_view pin={}){
    if(!fs::is_regular_file(p)||fs::file_size(p)>4*1024*1024)throw runtime_error("input");
    ifstream in(p,ios::binary);
    string body((istreambuf_iterator<char>(in)),{});
    if(!in||(!pin.empty()&&sha256(body)!=pin))throw runtime_error("input digest");
    return body;
}
static string tag(const string& d){return d.substr(0,4)+d.substr(5,2)+d.substr(8,2);}

static LevelMap calendar(){
    using namespace chrono;
    static constexpr pair<int,int> closed[]={
        {20150101,20150103},{20150218,20150224},{20150405,20150406},{20150501,20150503},
        {20150620,20150622},{20150903,20150905},{20151001,20151007},
        {20160101,20160103},{20160207,20160213},{20160402,20160404},{20160430,20160502},
        {20160609,20160611},{20160915,20160917},{20161001,20161007},
        {20170101,20170102},{20170127,20170202},{20170402,20170404},{20170429,20170501},
        {20170528,20170530},{20171001,20171008}};
    LevelMap data;
    for(auto d=idx::civil_day("2015-01-01");d<=idx::civil_day("2017-12-31");d+=days{1}){
        if(weekday(d).iso_encoding()>5)continue;
        const auto ymd=year_month_day(d);
        const int id=10000*int(ymd.year())+100*int(unsigned(ymd.month()))+int(unsigned(ymd.day()));
        if(any_of(begin(closed),end(closed),[&](auto x){return id>=x.first&&id<=x.second;}))continue;
        auto date=to_string(id);date.insert(6,"-");date.insert(4,"-");
        data[date]={};
    }
    if(data.size()!=732)throw runtime_error("grid");
    return data;
}

static const array<string,12> ids={"sh000300","sh000016","sh000905","sh000852","sz399006","sh000928",
    "sh000932","sh000933","sh000012","sh000013","sh000022","sh000061"};
static const array<string,12> names={"沪深300指数","上证50指数","中证小盘500指数","中证1000指数","创业板指",
    "中证能源指数","中证主要消费指数","中证医药卫生指数","上证国债指数","上证企业债指数","上证公司债指数","上证企债30指数"};

static void early(LevelMap& data,J& meta,const fs::path& root){
    for(size_t j=0;j<ids.size();++j){
        string code=ids[j].substr(2);
        bool cni=code=="399006";
        const bool pilot=code=="000852"||code=="000061"||cni;
        const auto folder=root/(pilot?"probe-2015":"additional-2015");
        auto raw=read(folder/(code+".json"));
        auto proof=read(folder/(code+".receipt.json"));
        auto r=strict_json(proof);
        const string expected=cni?"https://hq.cnindex.com.cn/market/market/getIndexDailyDataWithDataFormat?indexCode=399006&startDate=2015-01-01&endDate=2017-12-31&frequency=day":
                "https://www.csindex.com.cn/csindex-home/perf/index-perf?indexCode="+code+"&startDate=20150101&endDate=20171231";
        if(r.at("input_sha256")!=sha256(raw)||r.at("formal_eligible")!=false||
           r.at("received_ms")<r.at("started_ms")||r.at("url")!=expected)throw runtime_error("receipt");
        auto doc=strict_json(raw);
        auto& series=doc.at("data");
        if(cni&&(doc.at("code")!=200||series.at("indexCode")!=code||series.at("indexName")!=names[j]||
                 series.at("item").at(5)!="close"))throw runtime_error("CNI");
        if(!cni&&doc.at("code")!="200")throw runtime_error("CSI");
        auto& rows=cni?series.at("data"):series;
        size_t skip=0,valid=0;
        for(auto& row:rows){
            if(!cni&&(row.at("indexCode")!=code||row.at("indexNameCnAll")!=names[j]))throw runtime_error("identity");
            auto date=cni?row.at(0).get<string>():row.at("tradeDate").get<string>();
            if(!cni){date.insert(6,"-");date.insert(4,"-");}
            if(date=="2015-01-01"){++skip;continue;}
            const auto& value=cni?row.at(5):row.at("close");
            if(!data.contains(date)||!value.is_number()||!(value.get<double>()>0)||!data.at(date)[j].empty())
                throw runtime_error("level or day");
            data.at(date)[j]=value.dump();
            ++valid;
        }
        if(valid!=732||skip!=(cni?0:1))throw runtime_error("missing");
        r["receipt_sha256"]=sha256(proof);r["series"]=ids[j];r["excluded_20150101"]=skip;
        meta["sources"].push_back(r);
    }
}

static void overlap(LevelMap& data,J& meta,const fs::path& root){
    const array<string,2> names={"price","bond"};
    const array<string,2> pins={study_pin("price_levels"),
                                study_pin("bond_levels")};
    for(size_t k:{0,1}){
        auto raw=read(root/"extra/v1"/names[k]/"levels.csv",pins[k]);
        auto& m=meta["overlap"][names[k]];
        m["levels_sha256"]=pins[k];
        istringstream in(raw);
        const size_t first=k?8:0,width=k?4:8;
        string line;
        if(!getline(in,line))throw runtime_error("header");
        auto header=split(line,',');
        if(header.size()!=width+1)throw runtime_error("overlap width");
        for(size_t j=0;j<width;++j)if(header[j+1]!=ids[first+j])throw runtime_error("order");
        size_t n=0;
        while(getline(in,line)){
            auto fields=split(line,',');
            const string d(fields.at(0));
            if(d>"2020-12-31")break;
            if(d<"2018-01-02"||fields.size()!=width+1)throw runtime_error("overlap period");
            auto& v=data[d];
            for(size_t j=0;j<width;++j){
                if(!v[first+j].empty()||fields[j+1].empty())throw runtime_error("collision");
                v[first+j]=fields[j+1];
            }
            ++n;
        }
        if(n!=730)throw runtime_error("overlap");
        m["rows"]=n;
    }
}

int main(int argc,char** argv)try{
    if(argc!=3)return 2;
    fs::path root=argv[1],out=argv[2],stage=out.string()+".staging";
    if(fs::exists(out)||fs::exists(stage))throw runtime_error("new directory required");
    J m={{"version","ml10.shanghai.v3s.1"},{"evidence","scenario"},{"formal_eligible",false},
         {"decision_zone","Asia/Shanghai"},{"label_inputs",false},{"historical_published_at",nullptr},
         {"primary","price8.csv"},{"comparators",{"price12.csv","price12_lagBond1.csv"}},
         {"unit","arithmetic return in decimal units, CNY"},{"columns",ids},{"names",names},
         {"equity_end","scheduled close or earlier market-wide circuit breaker, no publication proof"},
         {"bond_end","15:00 day attribution only"},{"assumed_availability","15:05:00 scenario only"},
         {"lag_domestic_sessions",1},{"missing_return","empty"},{"preperiod_anchor",false}};
    auto data=calendar();
    early(data,m,root);overlap(data,m,root);
    if(data.size()!=1462)throw runtime_error("coverage");
    ostringstream levels,price,main,lag,clock,bclock,roles;
    for(auto f:{&levels,&price,&main,&lag})*f<<"date";
    for(size_t i=0;i<ids.size();++i){
        levels<<','<<ids[i];main<<','<<ids[i];lag<<','<<ids[i];
        if(i<8)price<<','<<ids[i];
    }
    for(auto f:{&levels,&price,&main,&lag})*f<<'\n';
    clock<<"date,prior_date,split,end_bj,visible_proxy_bj,end_utc_s,visible_proxy_utc_s,published_at,measured_received_at,status\n";
    bclock<<"date,prior_date,split,visible_proxy_bj,bond_from,bond_to,bond_end_proxy_bj,bond_published_at,measured_received_at,status\n";
    roles<<"date,split,analysis_stratum,original_v3_role,equity_session,equity_end_bj,bond_end_proven,actual_publication_proven\n";
    string prev,older,previous_bonds=",,,,";
    map<string,int> counts,years;
    for(auto& [d,points]:data){
        const auto y=d.substr(0,4);
        const string group=y=="2015"?"warmup":y=="2016"?"calibration":"test";
        const string stratum=y=="2017"?"new_2017":y>"2017"?"reused_2018_2020":"pretest";
        const string reused=y<"2018"?"none":y=="2018"?"warmup":"calibration";
        const string closing=d=="2016-01-04"?"133300":d=="2016-01-07"?"095800":"150000";
        auto end=quote_time(tag(d)+closing),decision=quote_time(tag(d)+"150500");
        ++counts[group];++years[y];
        clock<<d<<','<<prev<<','<<group<<','<<tag(d)<<closing<<','<<tag(d)<<"150500,"
             <<end<<','<<decision<<",,,"<<(prev.empty()?"no_prior":"scenario_only")<<'\n';
        bclock<<d<<','<<prev<<','<<group<<','<<tag(d)<<"150500,"<<older<<','<<prev<<','
              <<(prev.empty()?"":tag(prev)+"150000")<<",,,"<<(older.empty()?"no_prior_return":"scenario_only")<<'\n';
        roles<<d<<','<<group<<','<<stratum<<','<<reused<<','
             <<(closing=="150000"?"regular":"circuit_breaker")<<','<<tag(d)<<closing<<",0,0\n";
        ostringstream px,bond;
        px<<setprecision(17)<<d;bond<<setprecision(17);
        levels<<d;
        for(size_t i=0;i<ids.size();++i){
            const auto v=stod(points[i]);
            if(!(isfinite(v)&&v>0))throw runtime_error("nonpositive");
            levels<<','<<points[i];
            auto& dest=i<8?px:bond;
            dest<<',';
            if(!prev.empty())dest<<v/stod(data.at(prev)[i])-1;
        }
        levels<<'\n';price<<px.str()<<'\n';main<<px.str()<<bond.str()<<'\n';lag<<px.str()<<previous_bonds<<'\n';
        previous_bonds=bond.str();older=prev;prev=d;
    }
    if(counts["test"]!=974||prev!="2020-12-31")throw runtime_error("last day");
    if(!fs::create_directory(stage))throw runtime_error("stage");
    auto save=[&](const string& file,const string& body){
        ofstream o(stage/file,ios::binary);o<<body;o.close();if(!o)throw runtime_error("write");
        return sha256(body);
    };
    auto emit=[&](string file,const ostringstream& s){m["sha256"][file]=save(file,s.str());};
    emit("levels12.csv",levels);emit("price8.csv",price);emit("price12.csv",main);
    emit("price12_lagBond1.csv",lag);emit("clock.csv",clock);emit("bond_clock.csv",bclock);
    emit("year_roles.csv",roles);
    m["calendar_counts"]=counts;m["years"]=years;
    m["freeze_ms"]=chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    m["freeze_bj"]=iso_time(m["freeze_ms"].get<int64_t>()/1000);
    auto digest=save("manifest.json",m.dump(2)+"\n");
    save("manifest.sha256",digest+"  manifest.json\n");
    fs::rename(stage,out);
    cout<<m.at("freeze_bj")<<' '<<digest<<'\n'<<m.at("sha256").dump(2)<<'\n';
}catch(const exception& e){cerr<<e.what()<<"\n";return 1;}
