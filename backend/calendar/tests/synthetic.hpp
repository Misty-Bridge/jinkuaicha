#pragma once
// Artificial dates used only in offline tests. Never read as a real schedule.
#include "calendar.hpp"
#include <array>

namespace synthetic {
using namespace jkc::calendar;
using namespace std::chrono;
using std::string;
inline string date(Day day,bool sh) {
    const char* en[12]={"January","February","March","April","May","June","July","August","September",
                        "October","November","December"};
    const char* cnlabels[7]={"一","二","三","四","五","六","日"};
    const char* enlabels[7]={"Monday","Tuesday","Wednesday","Thursday","Friday","Saturday","Sunday"};
    auto ym=year_month_day(day);
    unsigned m=unsigned(ym.month()),d=unsigned(ym.day()),w=weekday(day).iso_encoding()-1;
    string suffix=d>=11&&d<=13?"th":d%10==1?"st":d%10==2?"nd":d%10==3?"rd":"th";
    if(sh)return std::to_string(m)+"月"+std::to_string(d)+"日（星期"+cnlabels[w]+"）";
    return en[m-1]+std::to_string(d)+suffix+"("+enlabels[w]+")";
}
constexpr Millis fetched=1829822400000LL; // a synthetic point in December 2027
inline Raw make(bool sh,int offset=0) {
    const char* cnlabels[7]={"元旦：","春节：","清明节：","劳动节：","端午节：","中秋节：","国庆节："};
    const char* enlabels[7]={"1.New Year","2.Spring Festival","3.Qingming Festival",
        "4.Labour Day","5.Dragon Boat Festival","6.Mid-Autumn Festival","7.National Day"};
    string html="<!doctype html><html><head><title>Test only</title></head><body>";
    html+=sh?"2028年休市安排":"Stock Market Holiday Schedule (2028)";
    std::array<Day,7> span={as_day(2028,1,3),as_day(2028,2,7),as_day(2028,4,4),as_day(2028,5,1),
                    as_day(2028,6,5),as_day(2028,9,18),as_day(2028,10,2)};
    for (int i=0;i<7;++i) {
        auto start=span[i];
        if(i==2) start+=days(offset);
        auto first=start-(sh && i==0?days(2):days(0)),last=start+(i==1?days(4):days(0));
        Day reopen=last+days(1);
        while(weekday(reopen).iso_encoding()>5)reopen+=days(1);
        html+="<p>";
        if(sh){
            html+=cnlabels[i]+date(first,true);
            if(first!=last)html+="至"+date(last,true);
            html+="休市，"+date(reopen,true)+"起照常开市。";
            if(i==1) html+="另外，"+date(start-days(1),true)+"为周末休市。";
        }else{
            html+=string(enlabels[i])+": The market will close ";
            if(first!=last)html+="from "+date(first,false)+" to "+date(last,false);
            else html+="on "+date(first,false);
            html+=" and resume trading on "+date(reopen,false)+".";
        }
        html+="</p>";
    }
    html+=sh?"相关公告：休市安排":"* The market will close on weekends.";
    html+="</body></html>";
    return {official_url(2028,sh),html,fetched};
}

} // namespace synthetic
