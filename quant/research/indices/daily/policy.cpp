#include "levels.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>

namespace idx::delivery {
using namespace std;
using namespace jkc::ingest;

string iso(const string& d){
    require(d.size()==8&&d.find_first_not_of("0123456789")==d.npos,"day");
    const string result=d.substr(0,4)+"-"+d.substr(4,2)+"-"+d.substr(6);
    require(iso_day(result),"day");
    return result;
}
string ymd(Ms stamp){
    string d=day_of(stamp/1000);
    return d.substr(0,4)+d.substr(5,2)+d.substr(8,2);
}
string slot_time(Ms stamp){
    auto d=iso_time((stamp+999)/1000);
    return d.substr(0,4)+d.substr(5,2)+d.substr(8,2)+d.substr(11,2)+d.substr(14,2)+d.substr(17,2);
}
string base_id(const string& id){
    return id.ends_with(":lag1")?id.substr(0,id.size()-5):id;
}
long double level(const string& raw){
    require(!raw.empty()&&raw.size()<=28&&raw.find_first_not_of("0123456789.")==raw.npos&&
            raw.front()!='.'&&raw.back()!='.',"points");
    const auto dot=raw.find('.');
    require(dot==string::npos||raw.size()-dot<=13,"point_scale");
    long double x{};
    auto [p,ec]=from_chars(raw.data(),raw.data()+raw.size(),x);
    require(ec==errc{}&&p==raw.data()+raw.size()&&isfinite(x)&&x>0&&x<1e12L,"points");
    return x;
}

static string basis(const string& id){
    static const set<string> price={"sh000300","sh000016","sh000905","sh000852",
                                    "sz399006","sh000928","sh000932","sh000933"};
    static const set<string> total={"csiH00300","csiH00016","csiH00905","csiH00852",
                                    "cni399606","csiH00928","csiH00932","csiH00933"};
    static const set<string> bond={"sh000012","sh000013","sh000022","sh000061"};
    if(price.contains(id))return "price";
    if(total.contains(id))return "total";
    if(bond.contains(id))return "bond";
    throw Block("unsupported_series");
}

Policy::Policy(const Path& home,Ms clock):root(home),x(root/"indices"),calendar(root,clock){
    folder(root/"selection");
    auto binding=read_file(root/"selection/identity.json",65536);
    identity=sha256(binding);
    auto ident=parse(binding);
    auto text=read_file(x/"authorization.json",65536);
    digest_id=sha256(text);
    auto auth=parse(text);
    series=str(auth,"series");source=str(auth,"source");
    require(auth.at("schema")=="ml10.grant.v1"&&auth.at("scope")=="forward"&&
            auth.at("allow_internal")==true&&auth.at("allow_derived_display").is_boolean()&&
            digest(str(auth,"policy_sha256"))&&digest(series)&&
            ident.at("scope")=="forward"&&ident.at("series")==series&&
            ident.at("ids")==auth.at("ids"),"authorization");
    require(source.size()<=80&&source.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-." )==string::npos,"source");
    display=auth.at("allow_derived_display").get<bool>();
    expires=number(auth,"expires_ms");
    require(number(auth,"approved_ms")<=clock&&clock<expires,"grant_time");
    const auto& ordered=auth.at("ids");
    require(ordered.is_array()&&!ordered.empty()&&ordered.size()<=32,"pool");
    for(auto& s:ordered){
        auto label=s.get<string>();
        auto id=base_id(label);
        auto kind=basis(id);
        require(label==id||kind=="bond","lag_scope");
        require(kinds.emplace(id,kind).second,"pool_duplicate");
        ids.push_back(label);
    }
}

void Policy::verify(Ms at)const{
    calendar.confirm(at);
    require(at<expires&&sha256(read_file(x/"authorization.json",65536))==digest_id&&
            sha256(read_file(root/"selection/identity.json",65536))==identity,"grant_changed");
}

string Policy::validate(const J& a,Ms received)const{
    static const set<string> fields={"id","day","basis","currency","unit","level","previous_close",
        "evidence","source_ms","first_visible_ms","received_ms","validated_ms","expires_ms",
        "raw_sha256","version","supersedes","withdrawn"};
    for(auto it=a.begin();it!=a.end();++it)require(fields.contains(it.key()),"unknown_field");
    const string id=str(a,"id"),d=str(a,"day"),e=str(a,"evidence");
    require(kinds.contains(id)&&str(a,"basis")==kinds.at(id)&&str(a,"currency")=="CNY"&&
            str(a,"unit")=="index_points"&&calendar.open(d),"identity_or_basis");
    const auto stamp=number(a,"source_ms"),visible=number(a,"first_visible_ms"),
               seen=number(a,"received_ms"),checked=number(a,"validated_ms");
    require(stamp<=visible&&visible<=seen&&seen<=checked&&checked<=received&&
            number(a,"expires_ms")>visible&&ymd(stamp)==d,"source_clock");
    const auto midnight_ms=midnight(iso(d))*1000;
    auto elapsed=stamp-midnight_ms;
    if(e=="official_final")require(elapsed==54000000,"not_final_time");
    else require(e=="intraday"&&((elapsed>=34200000&&elapsed<=41400000)||
                 (elapsed>=46800000&&elapsed<54000000)),"session");
    require(digest(str(a,"raw_sha256"))&&digest(str(a,"version")),"proof");
    if(a.contains("supersedes"))require(digest(str(a,"supersedes"))&&a.at("supersedes")!=a.at("version"),"revision");
    if(a.value("withdrawn",false)){
        require(a.contains("supersedes")&&!a.contains("level")&&!a.contains("previous_close"),"withdrawal");
    }else{
        level(str(a,"level"));
        if(a.contains("previous_close"))level(str(a,"previous_close"));
    }
    return (e=="intraday"?"Q":d)+"/"+id;
}

void Policy::observe(const J& batch,Ms seq,Ms received)const{
    require(batch.size()==5&&batch.at("schema")=="ml10.level.v1"&&batch.at("series")==series&&
            batch.at("source")==source&&number(batch,"sequence")==seq,"origin");
    const auto& rows=batch.at("items");
    require(rows.is_array()&&!rows.empty()&&rows.size()<=128,"batch");
    set<string> keys;
    for(const auto& row:rows){
        require(row.is_object(),"row");
        require(keys.insert(validate(row,received)).second,"duplicate_key");
    }
}
}
