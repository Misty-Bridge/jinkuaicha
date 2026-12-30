#pragma once
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace idx {
inline int digits(std::string_view s) {
    int result=0;
    for(char c:s){
        if(c<'0'||c>'9')throw std::invalid_argument("time digit");
        result=result*10+(c-'0');
    }
    return result;
}
inline std::chrono::sys_days civil_day(std::string_view d){
    using namespace std::chrono;
    if(d.size()!=10||d[4]!='-'||d[7]!='-')throw std::invalid_argument("civil date");
    year_month_day v=year{digits(d.substr(0,4))}/digits(d.substr(5,2))/digits(d.substr(8,2));
    if(!v.ok())throw std::invalid_argument("invalid date");
    return sys_days{v};
}
// Deliberately bounded portable offset table. Reject gaps, ambiguous wall
// times and out-of-vintage dates; never inherit the host's default timezone.
inline std::int64_t utc(std::string_view date,std::string_view time,std::string_view zone){
    using namespace std::chrono;
    auto day=civil_day(date);
    if(time.size()!=5||time[2]!=':')throw std::invalid_argument("time");
    int h=digits(time.substr(0,2)),m=digits(time.substr(3,2));
    auto ymd=year_month_day(day);
    int y=int(ymd.year());
    if(h>23||m>59||y<2018||y>2027)throw std::invalid_argument("time coverage");
    int off=8;
    if(zone=="America/New_York"){
        static constexpr std::pair<int,int> transitions[]={
#include "transitions.inc"
        };
        int d=y*10000+int(unsigned(ymd.month()))*100+int(unsigned(ymd.day()));
        auto [a,b]=transitions[y-2018];
        if((d==a&&h==2)||(d==b&&h==1))throw std::invalid_argument("nonunique local time");
        off=((d>a||(d==a&&h>=3))&&(d<b||(d==b&&h<1)))?-4:-5;
    }else if(zone!="Asia/Shanghai"&&zone!="Asia/Hong_Kong")throw std::invalid_argument("unknown market");
    return duration_cast<seconds>(day.time_since_epoch()+hours{h-off}+minutes{m}).count();
}
}
