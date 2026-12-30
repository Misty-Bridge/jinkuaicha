// Separate offline reader for domestic training windows. The original
// development screen and all predeclared panels remain unchanged.
#include "../cn_calendar.hpp"
#include "../index.hpp"
#include "jkc/ingest/source.hpp"
#include <charconv>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <sstream>

using namespace std;
using namespace jkc::ingest;
namespace fs=std::filesystem;
using J=nlohmann::json;

static size_t integer(string_view arg){
    size_t n{};
    auto [ptr,ec]=from_chars(arg.begin(),arg.end(),n);
    if(ec!=errc{}||ptr!=arg.end()||n==0)throw invalid_argument("positive count required");
    return n;
}
static string line(istream& in){
    string s;
    if(!getline(in,s)||s.size()>256*1024)throw invalid_argument("missing or oversize row");
    if(s.ends_with('\r'))s.pop_back();
    return s;
}
static bool domestic(string_view key){
    return key.size()==8&&(key.starts_with("sh000")||key.starts_with("sz399"))&&
           key.find_first_not_of("0123456789",2)==string::npos;
}
static double parse(string_view value){
    if(value.empty())return numeric_limits<double>::quiet_NaN();
    double x=0;
    auto [p,ec]=from_chars(value.begin(),value.end(),x);
    if(ec!=errc{}||p!=value.end()||!isfinite(x)||x<=-1)throw invalid_argument("return");
    return x;
}
static idx::Groups groups_from(istream& input){
    if(line(input)!="id,group,name")throw invalid_argument("catalog title");
    set<string> seen;
    idx::Groups g;
    while(input.peek()!=char_traits<char>::eof()){
        auto entry=line(input);
        auto values=split(entry,',');
        if(values.size()<3||values[0].empty()||!seen.emplace(values[0]).second)
            throw invalid_argument("catalog identity");
        const string id(values[0]),family(values[1]);
        if(!domestic(id)){
            if(family=="fx"||family=="foreign"||family=="fred")continue;
            throw invalid_argument("not a domestic index");
        }
        if(family!="industry"&&family!="theme"&&family!="broad"&&family!="bond")
            throw invalid_argument("unrecognized family");
        g.emplace(id,family);
    }
    if(g.empty()||g.size()>512)throw invalid_argument("catalog width");
    return g;
}

static J training(istream& input,istream& catalog,string cutoff,size_t w,size_t cap){
    if(w<126||w>252||cap<1||cap>512)throw invalid_argument("design");
    const auto last=idx::civil_day(cutoff);
    if(!idx::cn_session(last).value_or(false))throw invalid_argument("cutoff");
    const auto groups=groups_from(catalog);
    const string header=line(input);
    const auto fields=split(header,',');
    vector<string> ids;
    set<string> seen;
    if(fields.size()!=groups.size()+1||fields.at(0)!="date")throw invalid_argument("columns");
    for(size_t i=1;i<fields.size();++i){
        string id(fields[i]);
        if(!groups.contains(id)||!seen.insert(id).second)throw invalid_argument("column ID");
        ids.push_back(id);
    }
    deque<string> window;
    optional<chrono::sys_days> previous;
    // Stop on the cutoff row. A later appended observation cannot enter
    // the values, exclusion decisions, correlations, or the input hash.
    for(;;){
        auto record=line(input);
        if(record.size()<11||record[10]!=',')throw invalid_argument("date");
        auto d=idx::civil_day(string_view(record).substr(0,10));
        if(!idx::cn_session(d).value_or(false)||d>last)throw invalid_argument("trade date");
        if(previous){
            auto expected=*previous+chrono::days{1};
            while(!idx::cn_session(expected).value())expected+=chrono::days{1};
            if(d!=expected)throw invalid_argument("nonconsecutive grid");
        }
        previous=d;
        window.push_back(std::move(record));
        if(window.size()>w)window.pop_front();
        if(d==last)break;
    }
    if(window.size()!=w)throw invalid_argument("short history");
    idx::Panel panel;
    string bytes=header+"\n";
    for(auto& record:window){
        const auto cells=split(record,',');
        if(cells.size()!=fields.size())throw invalid_argument("row shape");
        for(size_t j=0;j<ids.size();++j)panel[ids[j]].push_back(parse(cells[j+1]));
        bytes+=record+"\n";
    }
    map<string,string> excluded;
    for(auto& [id,x]:panel){
        if(!all_of(x.begin(),x.end(),[](double v){return isfinite(v);}))excluded[id]="missing";
        else if(all_of(x.begin(),x.end(),[&](double v){return v==x.front();}))excluded[id]="constant";
    }
    for(auto& [id,_]:excluded)panel.erase(id);
    auto mapping=idx::select(panel,groups,0,w,cap);
    const auto group_hash=sha256(J(groups).dump());
    J out={{"schema","ml10.domestic.screen.v1"},{"first_return",window.front().substr(0,10)},
           {"through",cutoff},{"rows",w},{"cap",cap},{"columns",ids.size()},
           {"training_sha256",sha256(bytes)},{"families_sha256",group_hash},
           {"clustering","positive Pearson >= 0.90 in same family"},
           {"duplicates","direct Pearson >= 0.995 to earlier same-family representative"},
           {"members",J::array()},{"formal_eligible",false}};
    size_t count=0;
    for(auto& id:ids){
        J m={{"id",id},{"family",groups.at(id)},{"cluster",nullptr},
             {"duplicate",nullptr},{"keep",false}};
        if(auto it=mapping.find(id);it!=mapping.end()){
            auto& x=it->second;
            m["cluster"]=x.cluster;m["duplicate"]=x.duplicate;m["keep"]=x.keep;
            m["reason"]=x.keep?"kept":x.duplicate==id?"cap":"duplicate";
            count+=x.keep;
        }else m["reason"]=excluded.contains(id)?excluded.at(id):"numerical";
        out["members"].push_back(std::move(m));
    }
    out["retained"]=count;
    out["mapping_sha256"]=sha256(out["members"].dump());
    return out;
}

int main(int argc,char** argv)try{
    if(argc!=5)throw invalid_argument("index_screen FULL-DIR CUTOFF ROWS CAP");
    const fs::path root=argv[1];
    ifstream input(root/"returns.csv"),catalog(root/"catalog.csv");
    const auto result=training(input,catalog,argv[2],integer(argv[3]),integer(argv[4]));
    cout<<result.dump(2)<<'\n';
    return result.at("retained")==0?3:0;
}catch(const exception& err){cerr<<"screen: "<<err.what()<<"\n";return 2;}
