#include "markets.hpp"
#include "levels.hpp"
#include "../cn_calendar.hpp"
#include <utility>

namespace idx::delivery {
using namespace std;
using jkc::ingest::sha256;
namespace cal=jkc::calendar;
static J load_pins(const Path& root,string& stamp){
    folder(root/"calendar");
    auto bytes=read_file(root/"calendar/approved.json",32768);
    stamp=sha256(bytes);
    auto policy=parse(bytes);
    require(policy.at("schema")=="cn.exchange.approval.v1"&&policy.at("versions").is_object()&&
            !policy.at("versions").empty(),"calendar_approval");
    return policy.at("versions");
}
Markets::Markets(Path home,Ms at):root(std::move(home)),requested(at){
    try{pins=load_pins(root,approval);}
    catch(const exception&){throw Block("calendar_approval");}
}
const cal::Calendar& Markets::get(int year)const{
    if(auto it=loaded.find(year);it!=loaded.end())return it->second;
    const string key=to_string(year);
    require(pins.contains(key)&&pins.at(key).is_string(),"calendar_unconfirmed");
    try{
        auto y=cal::load(root,year,pins.at(key).get<string>(),requested);
        // For already settled vintages, compare all days. Future years need
        // the approved dual-source reader even when the old table ends.
        for(auto d=cal::as_day(year);d<cal::as_day(year+1);d+=chrono::days{1}){
            if(auto old=cn_session(d);old.has_value())
                require(y.session(cal::ymd(d))==old,"calendar_conflict");
        }
        return loaded.emplace(year,std::move(y)).first->second;
    }catch(const Block&){throw;}
    catch(const exception&){throw Block("calendar_invalid");}
}
bool Markets::open(const string& d)const{
    auto text=iso(d);
    auto state=get(stoi(text.substr(0,4))).session(text);
    require(state.has_value(),"calendar_day");
    return *state;
}
string Markets::previous(const string& day)const{
    Ms t=1000*jkc::ingest::midnight(iso(day));
    for(int n=0;n<24;++n){
        t-=86400000;
        auto d=ymd(t);
        if(open(d))return d;
    }
    throw Block("calendar_gap");
}
J Markets::versions()const{
    J bound=J::object();
    for(auto& [year,v]:loaded)bound[to_string(year)]=v.version;
    return bound;
}
void Markets::confirm(Ms at)const{
    try{
        string stamp;
        load_pins(root,stamp);
        require(stamp==approval&&at>=requested,"calendar_changed");
        for(auto& [key,y]:loaded){
            auto copy=cal::load(root,key,y.version,at);
            require(copy.version==y.version,"calendar_changed");
        }
    }catch(const exception&){throw Block("calendar_changed");}
}
}
