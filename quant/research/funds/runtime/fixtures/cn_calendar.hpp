#pragma once
#ifndef FUND_RECEIPT_PAPER
#error "The synthetic calendar is limited to paper fixtures."
#endif
#include <chrono>
#include <optional>
namespace idx {
inline std::optional<bool> cn_session(std::chrono::sys_days day) {
    auto d=std::chrono::year_month_day(day);
    int key=int(d.year())*10000+int(unsigned(d.month()))*100+int(unsigned(d.day()));
    switch (key) {
        case 20240102: case 20240103: case 20240628: case 20240701:
        case 20240702: case 20240930: case 20241231:
        case 20261229: case 20261230: case 20261231:
        case 20270104: case 20270105: return true;
        case 20240101: case 20240629: case 20240630: case 20241229:
        case 20261227: case 20270101: case 20270102: case 20270103: return false;
        default: return std::nullopt;
    }
}
}
