// A fictional calendar for shape checks. No operating date or source is published.
#include <calendar_reader.hpp>
#include <iostream>
#include <utility>

namespace {
using namespace jkc::calendar;
using namespace std::chrono;
using std::string;
int checks=0;
void check(bool ok) {
    if (!ok) throw std::runtime_error("reader contract");
    ++checks;
}
template<class F> void reject(F f) {
    try {f();} catch (const std::exception&) {++checks;return;}
    throw std::runtime_error("invalid calendar accepted");
}
Millis stamp(Day day) {
    return duration_cast<milliseconds>(day.time_since_epoch()-hours(8)).count();
}
Json sample(int y) {
    Json table=Json::object(),src=Json::object();
    auto instant=stamp(as_day(y));
    int n=0;
    for(auto d=as_day(y);d<as_day(y+1);d+=days(1)) {
        const bool open=weekday(d).iso_encoding()<=5 && d>=as_day(y,1,12);
        n+=open;
        table[ymd(d)]=open;
    }
    const auto digest=sha256(table.dump());
    for(bool sh:{true,false}) {
        src[sh?"sse":"szse"]={{"url",official_url(y,sh)},{"sha256",sha256(sh?"fixture-a":"fixture-b")},
            {"document_date",ymd(annual_document_date(y,sh))},{"fetched_ms",instant-1},
            {"calendar_sha256",digest}};
    }
    Json d={{"schema","cn.exchange.calendar.v1"},{"year",y},{"valid_from",ymd(as_day(y))},
            {"valid_until",ymd(as_day(y+1)-days(1))},{"verified_ms",instant},{"usable_from_ms",instant},
            {"timezone","Asia/Shanghai"},{"scope","schedule"},{"days",table},{"open_days",n},
            {"closed_days",int(table.size())-n},{"sources",src}};
    d["version"]=compute_version(d);
    return d;
}
}
int main() {
    try {
        for (int y:{2025,2026,2027}) {
            auto doc=sample(y);
            const auto now=stamp(as_day(y));
            const auto pin=doc.at("version").get<string>();
            const auto cal=verify(canonical(doc.dump()+"\n"),y,pin,now);
            check(local_year(now-1)==y-1 && local_year(now)==y);
            check(cal.year==y && cal.days.size()==365);
            check(cal.session(ymd(as_day(y)))==false && !cal.session(ymd(as_day(y+1))));
            check(!cal.session("invalid"));
            reject([&]{verify(doc,y,pin,now-1);});
            reject([&]{verify(doc,y+1,pin,now);});
            reject([&]{verify(doc,y,sha256("unapproved"),now);});
            auto changed=doc;
            changed["days"].erase(ymd(as_day(y)));
            changed["version"]=compute_version(changed);
            reject([&]{verify(changed,y,changed.at("version").get<string>(),now);});
            changed=doc;
            changed["sources"]["sse"]["url"]=official_url(y,false);
            changed["version"]=compute_version(changed);
            reject([&]{verify(changed,y,changed.at("version").get<string>(),now);});
            changed=doc;
            changed["sources"]["szse"]["document_date"]=ymd(as_day(y,1,1));
            changed["version"]=compute_version(changed);
            reject([&]{verify(changed,y,changed.at("version").get<string>(),now);});
        }
        reject([]{official_url(2024,false);});
        reject([]{canonical("{\"year\":1,\"year\":2}");});
        std::cout<<"PASS reader checks="<<checks<<"\n";
        return 0;
    }catch (const std::exception&) {
        std::cerr<<"calendar reader test failed after "<<checks<<" checks\n";
        return 1;
    }
}
