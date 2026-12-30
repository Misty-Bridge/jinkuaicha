#pragma once
#include "cn_calendar.hpp"
#include "zones.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>

namespace idx::cross {
using Day=std::chrono::sys_days;
using std::chrono::days;
using Epoch=std::int64_t;
enum class Venue { US, HK, H10 };
enum class State { closed, half, regular };
inline std::string date(Day d){
    const std::chrono::year_month_day v(d);
    auto two=[](unsigned n){return std::to_string(n+100).substr(1);};
    return std::to_string(int(v.year()))+"-"+two(unsigned(v.month()))+"-"+two(unsigned(v.day()));
}
inline State scheduled(Venue v,Day d){
    using namespace std::chrono;
    auto ymd=year_month_day(d);
    int year=int(ymd.year());
    if(year<2024||year>2026)throw std::invalid_argument("market schedule vintage");
    if(weekday(d).iso_encoding()>5)return State::closed;
    int k=year*10000+int(unsigned(ymd.month())*100+unsigned(ymd.day()));
    // The Carter mourning day closed US equities but not the H.10 series.
    static const std::set<int> common={
        20240101,20240115,20240219,20240527,20240619,20240704,20240902,20241128,20241225,
        20250101,20250120,20250217,20250526,20250619,20250704,20250901,20251127,20251225,
        20260101,20260119,20260216,20260525,20260619,20260703,20260907,20261126,20261225};
    static const std::set<int> us_stock={20240329,20250109,20250418,20260403};
    static const std::set<int> us_half={20240703,20241129,20241224,20250703,20251128,20251224,
                                        20261127,20261224};
    static const std::set<int> fx_nd={20241014,20241111,20251013,20251111,20261012,20261111};
    static const std::set<int> hk_closed={
        20240101,20240212,20240213,20240329,20240401,20240404,20240501,20240515,
        20240610,20240701,20240906,20240918,20241001,20241011,20241225,20241226,
        20250101,20250129,20250130,20250131,20250404,20250418,20250421,20250501,20250505,
        20250701,20251001,20251007,20251029,20251225,20251226,
        20260101,20260217,20260218,20260219,20260403,20260406,20260407,20260501,
        20260525,20260619,20260701,20261001,20261019,20261225};
    static const std::set<int> hk_half={20240209,20241224,20241231,20250128,20251224,
                                        20251231,20260216,20261224,20261231};
    if(v==Venue::HK)return hk_closed.contains(k)?State::closed:hk_half.contains(k)?State::half:State::regular;
    if(common.contains(k))return State::closed;
    if(v==Venue::H10)return fx_nd.contains(k)?State::closed:State::regular;
    if(us_stock.contains(k))return State::closed;
    return us_half.contains(k)?State::half:State::regular;
}

struct Expected{
    Day day;
    Epoch event;
    Epoch public_proxy;
    Epoch eligible_proxy;
    State state;
};
inline Expected timing(Venue v,Day d){
    using namespace std::chrono;
    auto state=scheduled(v,d);
    if(state==State::closed)throw std::invalid_argument("closed market");
    if(v==Venue::H10){
        auto release=d+days{8-int(weekday(d).iso_encoding())};
        while(scheduled(Venue::H10,release)==State::closed)release+=days{1};
        auto event=utc(date(d),"12:00","America/New_York");
        auto publication=utc(date(release),"16:15","America/New_York");
        auto lag=utc(date(d+days{10}),"00:00","Asia/Shanghai");
        return {d,event,publication,std::max(publication,lag),state};
    }
    bool half=state==State::half;
    auto event=v==Venue::US?utc(date(d),half?"13:00":"16:00","America/New_York"):
                            utc(date(d),half?"12:10":"16:10","Asia/Hong_Kong");
    // Market close plus an explicit scenario buffer. Never a received stamp.
    return {d,event,event+300,event+300,state};
}
inline Expected latest(Venue v,Day valuation){
    const auto cutoff=utc(date(valuation),"15:05","Asia/Shanghai");
    const auto upper=v==Venue::H10?valuation-days{10}:valuation;
    for(int n=0;n<14;++n){
        auto d=upper-days{n};
        if(scheduled(v,d)==State::closed)continue;
        auto target=timing(v,d);
        if(target.eligible_proxy<=cutoff)return target;
    }
    throw std::runtime_error("calendar gap");
}
inline std::string state_label(State s){
    switch(s){
        case State::regular:return "regular";
        case State::half:return "early";
        case State::closed:return "closed";
    }
    throw std::logic_error("session");
}
}
