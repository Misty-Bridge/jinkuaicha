#include "fx.hpp"
#include "../cross.hpp"
#include "../index.hpp"
#include "../zones.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <cmath>
#include <set>
#include <sstream>

namespace idx::delivery::fed {
using namespace std;
using namespace jkc::ingest;
using namespace std::chrono;
static constexpr Ms day=86400000;
namespace fs=std::filesystem;

static unsigned integer(string_view text){
    unsigned n=0;
    auto [ptr,ec]=from_chars(text.begin(),text.end(),n);
    require(ec==errc{}&&ptr==text.end()&&n,"invalid_date");
    return n;
}
static int month_number(string name){
    static const array<string,12> labels={"January","February","March","April","May","June","July",
                                          "August","September","October","November","December"};
    if(name.ends_with('.'))name.pop_back();
    for(size_t i=0;i<labels.size();++i){
        if(name==labels[i]||name==labels[i].substr(0,3)||(i==8&&name=="Sept"))return int(i)+1;
    }
    throw Block("month");
}
static sys_days release_date(const string& page){
    const string prefix="Release Date:";
    auto p=page.find(prefix);
    require(p!=page.npos&&page.find(prefix,p+1)==page.npos,"release_date");
    p+=prefix.size();
    auto q=page.find('<',p);
    require(q!=page.npos&&q-p<64,"release");
    istringstream line(trim(page.substr(p,q-p)));
    string m,d,y,junk;
    require(bool(line>>m>>d>>y)&&!(line>>junk)&&d.ends_with(',')&&y.size()==4,"release");
    d.pop_back();
    const auto year=integer(y);
    const auto month=month_number(m);
    const auto number=integer(d);
    require(year>=2018&&year<=2027&&number<=31,"calendar_unknown");
    const auto date=chrono::year{int(year)}/unsigned(month)/number;
    require(date.ok(),"release");
    return sys_days{date};
}
static void expected_day(string text,sys_days date){
    istringstream stream(text);
    string m,d,junk;
    require(bool(stream>>m>>d)&&!(stream>>junk),"day_header");
    auto calendar=year_month_day(date);
    require(month_number(m)==int(unsigned(calendar.month()))&&integer(d)==unsigned(calendar.day()),"wrong_week");
}
static double parse_rate(const string& s){
    if(s=="ND")return 0;
    const auto x=decimal(s);
    require(x&&isfinite(*x)&&*x>0,"rate");
    return *x;
}

J extract(const string& bytes,Ms observed){
    auto page=decode_page(bytes);
    require(page.find("Foreign Exchange Rates -- H.10 Weekly")!=page.npos&&
            page.find("currency units per U.S. dollar")!=page.npos,"document");
    const auto release=release_date(page);
    const auto issued=cross::date(release);
    const auto release_day=1000*idx::utc(issued,"00:00","America/New_York");
    require(release_day<=observed&&observed-release_day<14*day,"old_or_future_release");
    auto first=release-days{int(weekday(release).iso_encoding())+6};
    vector<string> header,cny,hkd;
    for(auto& grid:tables(page)){
        if(grid.empty()||grid.front().size()!=7||grid.front()[0]!="COUNTRY"||grid.front()[1]!="CURRENCY")continue;
        require(header.empty(),"ambiguous_tables");
        header=grid.front();
        for(auto& row:grid){
            if(row.empty()||(row[0]!="CHINA, P.R."&&row[0]!="HONG KONG"))continue;
            bool chinese=row[0]=="CHINA, P.R.";
            auto& dest=chinese?cny:hkd;
            require(dest.empty()&&row.size()==7&&row[1]==(chinese?"YUAN":"DOLLAR"),"ambiguous_currency");
            dest=row;
        }
    }
    require(!cny.empty()&&!hkd.empty(),"missing_market");
    J series=J::array();
    for(int i=0;i<5;++i){
        const auto d=first+days{i};
        expected_day(header[i+2],d);
        auto a=parse_rate(cny[i+2]),b=parse_rate(hkd[i+2]);
        require((a==0)==(b==0),"partial_fix");
        J row={{"date",cross::date(d)},{"status",a?"ok":"ND"},
               {"cny_per_usd",nullptr},{"hkd_per_usd",nullptr},{"cny_per_hkd",nullptr}};
        if(a){
            row["cny_per_usd"]=cny[i+2];row["hkd_per_usd"]=hkd[i+2];
            row["cny_per_hkd"]=idx::cny(1,a,b);
        }
        series.push_back(row);
    }
    J good=J::array();
    for(auto& v:series)if(v.at("status")=="ok")good.push_back(v);
    require(good.size()>=2,"short_week");
    auto& a=good.at(good.size()-2);auto& b=good.back();
    const auto cny0=parse_rate(str(a,"cny_per_usd")),cny1=parse_rate(str(b,"cny_per_usd"));
    const auto h0=a.at("cny_per_hkd").get<double>(),h1=b.at("cny_per_hkd").get<double>();
    require(isfinite(cny1/cny0)&&isfinite(h1/h0),"ratio");
    return {{"released_on_ny",issued},{"release_day_ms",release_day},
            {"fixings",series},{"from",a.at("date")},{"to",b.at("date")},
            {"usd_cny_change",cny1/cny0-1.0},{"hkd_cny_change",h1/h0-1.0}};
}

static J status(const string& code){
    return {{"schema","ml10.h10.v1"},{"source",url},{"status",code},{"scope","weekly_reference"},
            {"credit","Board of Governors of the Federal Reserve System, H.10 Foreign Exchange Rates"},
            {"formal_eligible",false},{"first_visible_ms",nullptr},{"intraday",false},
            {"allow_derived_display",false}};
}

static J view(const Path& book,const J& head,Ms at){
    if(head.empty())return status("missing");
    J result=status(str(head,"status"));
    result["next_ms"]=number(head,"next_ms");
    result["sequence"]=number(head,"sequence");
    result["attempt_ms"]=number(head,"attempt_ms");
    if(head.at("status")!="ready")return result;
    const auto& entry=head.at("good");
    const auto body=read_file(book/"raw"/(str(entry,"input_sha256")+".html"));
    require(entry.at("input_sha256")==sha256(body),"payload_digest");
    const auto observed=number(entry,"received_ms"),checked=number(entry,"validated_ms");
    require(checked>=observed&&checked<=at,"observed_clock");
    const auto table=extract(body,observed);
    require(entry.at("version")==hash(table),"rate_binding");
    if(at>=number(table,"release_day_ms")+14*day){
        result["status"]="expired";return result;
    }
    result["series"]=table;
    result.update(entry);
    return result;
}

J run(const Path& root,bool update,const Fetch& fetch,const Clock& wall){
    folder(root);const auto home=root/"indices";folder(home,update);
    const auto book=home/"fx";folder(book,update);folder(book/"raw",update);folder(book/"journal",update);
    const auto pointer=book/"head.json";
    optional<Lock> guard;
    if(update)guard.emplace(book/"worker.lock");
    auto start=wall();
    J state=J::object();
    Ms seq=0;
    if(fs::exists(pointer)){
        auto p=parse(read_file(pointer,4096));
        seq=number(p,"sequence");
        auto last=read_file(book/"journal"/(to_string(seq)+".json"));
        require(p.at("digest")==sha256(last),"ledger_digest");
        state=parse(last);
        require(state.at("sequence")==seq&&number(state,"attempt_ms")<=start,"ledger_clock");
        if(!update||start<number(state,"next_ms"))return view(book,state,start);
    }
    if(!update)return status("missing");
    const auto pending=book/"journal"/(to_string(seq+1)+".json");
    if(fs::exists(pending)){
        // A crash between the record and pointer updates does not trigger
        // another network call or move the receipt time forward.
        auto bytes=read_file(pending);
        auto item=parse(bytes);
        require(item.at("sequence")==seq+1&&number(item,"attempt_ms")<=start&&
                item.at("previous")==hash(state),"journal_conflict");
        save(pointer,compact({{"sequence",seq+1},{"digest",sha256(bytes)}}),true);
        return view(book,item,start);
    }
    J next={{"sequence",seq+1},{"previous",hash(state)},{"started_ms",start},{"source",url}};
    if(state.contains("good"))next["good"]=state.at("good");
    Reply r;
    try{r=fetch();}catch(const exception&){r.status=0;}
    const auto received=wall();
    require(start<=received,"rollback");
    next["http_status"]=r.status;
    next["transport_code"]=r.transport_code;
    Ms delay=day;
    if(r.status==200&&!r.bytes.empty()){
        auto key=sha256(r.bytes);
        const auto raw=book/"raw"/(key+".html");
        if(!fs::exists(raw))save(raw,r.bytes,false);
        require(read_file(raw)==r.bytes,"raw");
        next["input_sha256"]=key;
        next["received_ms"]=received;
        try{
            auto parsed=extract(r.bytes,received);
            const auto version=hash(parsed);
            if(next.contains("good")){
                auto& older=next["good"];
                require(parsed.at("released_on_ny")>=older.at("released_on_ny"),"release_regression");
                if(older.at("version")!=version)next["replaces"]=older.at("version");
            }
            if(!next.contains("good")||next.at("good").at("version")!=version)
                next["good"]={{"version",version},{"released_on_ny",parsed.at("released_on_ny")},
                              {"input_sha256",key},{"received_ms",received},{"validated_ms",wall()}};
            next["status"]="ready";next["failures"]=0;
        }catch(const exception&){next["status"]="unverified_release";next["failures"]=1;}
    }else{
        const bool pause=(r.status>=300&&r.status<500);
        int failures=min(8,state.value("failures",0)+1);
        next["status"]=pause?"source_paused":"fetch_failed";next["failures"]=failures;
        if(!pause)delay=failures==1?900000:failures==2?3600000:21600000;
    }
    const auto done=wall();
    require(done>=received,"rollback");
    next["attempt_ms"]=done;
    next["next_ms"]=done+max(delay,r.retry_after_ms);
    const auto bytes=compact(next);
    save(pending,bytes,false);
    save(pointer,compact({{"sequence",seq+1},{"digest",sha256(bytes)}}),true);
    return view(book,next,done);
}
}
