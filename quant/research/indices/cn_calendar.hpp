#pragma once
#include <chrono>
#include <optional>
#include <utility>

namespace idx {
// Annual SSE/SZSE holiday circulars. Unlisted years cannot unlock a quote.
// Scheduled sessions only; broker/vendor outages are not holidays.
inline constexpr char calendar_id[]="cn-2024-2027-r1";
inline std::optional<bool> cn_session(std::chrono::sys_days local_day) {
    using namespace std::chrono;
    auto ymd=year_month_day(local_day);
    int y=int(ymd.year());
    if (y<2024 || y>2027) return {};
    if (weekday(local_day).iso_encoding()>5) return false;
    int date=y*10000+int(unsigned(ymd.month())*100+unsigned(ymd.day()));
    static constexpr std::pair<int,int> closed[]={
        {20240101,20240101},{20240209,20240217},{20240404,20240406},
        {20240501,20240505},{20240610,20240610},{20240915,20240917},{20241001,20241007},
        {20250101,20250101},{20250128,20250204},{20250404,20250406},
        {20250501,20250505},{20250531,20250602},{20251001,20251008},
        {20260101,20260103},{20260215,20260223},{20260404,20260406},
        {20260501,20260505},{20260619,20260621},{20260925,20260927},{20261001,20261007},
        {20270101,20270103},{20270205,20270213},{20270403,20270405},
        {20270501,20270505},{20270609,20270609},{20270915,20270915},{20271001,20271007}
    };
    for (auto [first,last]:closed) if(date>=first&&date<=last) return false;
    return true;
}
}
