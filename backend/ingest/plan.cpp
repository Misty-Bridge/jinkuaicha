#include "jkc/ingest/plan.hpp"
#include "jkc/ingest/basic.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <set>
#include <stdexcept>

namespace jkc::ingest {
namespace {
constexpr Second offset = at(8);
int digits(std::string_view text) {
    int n = 0;
    for (char c : text) {
        if (c < '0' || c > '9') throw std::invalid_argument("invalid_timestamp");
        n = n*10 + c - '0';
    }
    return n;
}
}
Second midnight(std::string_view d) {
    using namespace std::chrono;
    if (!iso_day(d)) throw std::invalid_argument("invalid_date");
    auto date = year(digits(d.substr(0,4))) / digits(d.substr(5,2)) / digits(d.substr(8,2));
    return duration_cast<seconds>(sys_days{date}.time_since_epoch()).count() - offset;
}
std::string day_of(Second t) {
    using namespace std::chrono;
    if (t < -2209017600LL || t > 7258118399LL) throw std::invalid_argument("time_range");
    year_month_day d(floor<days>(sys_seconds{seconds(t + offset)}));
    char buf[24];
    std::snprintf(buf, sizeof buf, "%04d-%02u-%02u", int(d.year()), unsigned(d.month()), unsigned(d.day()));
    return buf;
}
int second_of(Second t) {
    return static_cast<int>(((t % 86400) + offset + 86400) % 86400);
}
std::string iso_time(Second t) {
    auto date = day_of(t);
    int s = second_of(t);
    char buf[32];
    std::snprintf(buf, sizeof buf, "T%02d:%02d:%02d+08:00", s/3600, s/60%60, s%60);
    return date + buf;
}
Second parse_time(std::string_view text) {
    if ((text.size() != 25 && (text.size() < 27 || text.size() > 32 || text[19] != '.'))
        || !text.ends_with("+08:00") || text[10] != 'T' || text[13] != ':' || text[16] != ':')
        throw std::invalid_argument("invalid_timestamp");
    if (text.size() > 25) digits(text.substr(20,text.size()-26));
    int h = digits(text.substr(11,2)), m = digits(text.substr(14,2)), s = digits(text.substr(17,2));
    if (h>=24 || m>=60 || s>=60) throw std::invalid_argument("invalid_clock");
    return midnight(text.substr(0,10)) + at(h,m,s);
}
Second quote_time(std::string_view raw) {
    if (raw.size()!=14) throw std::invalid_argument("invalid_quote_time");
    auto s = std::string(raw);
    return parse_time(s.substr(0,4)+"-"+s.substr(4,2)+"-"+s.substr(6,2)+"T"+s.substr(8,2)
        +":"+s.substr(10,2)+":"+s.substr(12,2)+"+08:00");
}
bool quote_source_window(int s) {
    return (s >= at(9,25) && s <= at(11,30)) || (s >= at(13) && s <= at(15,10));
}
bool meets95(std::size_t n, std::size_t total) {
    return total > 0 && n <= total && n >= total - total/20;
}
std::string Job::batch_id() const {
    return "jkc-" + std::to_string(id) + "-" + std::to_string(attempt);
}

std::vector<Plan> plan_day(const std::string& day, std::optional<bool> trading) {
    using namespace std::chrono;
    auto base = midnight(day);
    auto dow = weekday(floor<days>(sys_seconds{seconds(base+offset)})).iso_encoding();
    std::vector<Plan> tasks;
    auto add = [&](std::string kind, int slot, int end, int attempts, int delay = 0) {
        tasks.push_back({std::move(kind),day,slot,base+slot+delay,base+end,attempts});
    };
    if (dow==1) add("scan",at(8,30),at(8,55),2);
    if (dow<=5) add("info",at(9),at(12),3);
    if (dow==6) add("holdings",at(8),at(20),3);
    for (int h=0; h<24; h+=2) add("nav",at(h),at(h+1,55),3);
    add("maintenance",at(8,10),at(23,55),3);
    if (trading != true) return tasks;
    add("roster",at(9,10),at(9,30),3);
    add("roster",at(15,12),at(16),3);
    for (int slot=at(9,25); slot<at(23); slot+=300) {
        if (slot>at(11,30) && slot<at(13)) continue;
        if (slot>=at(9,30) && slot<=at(15,10)) {
            // Start after the exchange transition. Never turn 14:59 into a closing quote.
            int delay = slot==at(13) || slot==at(15) ? 20 : slot==at(9,30) ? 5 : 0;
            int end = slot + ((slot==at(11,30) || slot==at(15,10)) ? 60 : 300);
            add("realtime",slot,end,3,delay);
        }
        add("estimate",slot,slot+300,2);
    }
    add("save_estimate",at(16),at(16,5),2);
    add("history",at(20,30),at(23,40),3);
    add("zero",at(15,15),at(16),1); // preserve same-day official witnesses while feeds roll
    add("zero",at(20,45),at(23,59),3);
    add("adjusted",at(21,15),at(23,55),3);
    // Calendar day after the trade, even on holidays. Scope catch-up to witnessed days.
    add("archive",at(8,30),at(24*8),4,86400);
    return tasks;
}
std::optional<Second> next_retry(const Job& j, Second now) {
    if (j.attempt < 1 || j.attempt >= j.budget || now >= j.deadline) return {};
    int delay = 30;
    if (j.kind=="realtime") {
        bool last = j.slot==at(11,30) || j.slot==at(15,10);
        delay = last ? (j.attempt==1 ? 8 : 12) : (j.attempt==1 ? 25 : 50);
    } else if (j.kind=="archive") {
        delay = j.attempt==1 ? 600 : j.attempt==2 ? 1200 : 1800;
    } else if (j.kind=="history" || j.kind=="zero") {
        delay = j.attempt==1 ? 600 : 1800;
    } else if (j.kind=="info" || j.kind=="nav" || j.kind=="holdings") {
        delay = j.attempt==1 ? 120 : 600;
    }
    if (now+delay >= j.deadline) return {};
    return now+delay;
}

std::vector<InfoPick> info_rotation(std::vector<std::string> codes,
    const std::string& cursor, const std::vector<std::string>& priority,
    const std::vector<std::string>& failed, std::size_t cap) {
    std::sort(codes.begin(),codes.end());
    if (std::adjacent_find(codes.begin(),codes.end())!=codes.end() ||
        !std::all_of(codes.begin(),codes.end(),valid_code))
        throw std::invalid_argument("invalid_roster");
    const auto size = std::min(cap,codes.size());
    std::set<std::string> picked;
    std::vector<InfoPick> result;
    auto reserve = [&](const std::vector<std::string>& source, std::string lane) {
        for (const auto& c: source) {
            if (picked.size() >= size/2) break;
            if (std::binary_search(codes.begin(),codes.end(),c) && picked.insert(c).second)
                result.push_back({c,lane});
        }
    };
    reserve(priority,"priority");
    reserve(failed,"retry");
    // Even when the previous cursor was delisted, continue in lexical order.
    auto pivot = std::upper_bound(codes.begin(),codes.end(),cursor);
    std::rotate(codes.begin(),pivot,codes.end());
    for (const auto& c: codes) {
        if (result.size() >= size) break;
        if (picked.insert(c).second) result.push_back({c,"rotation"});
    }
    return result;
}
} // namespace jkc::ingest
