#pragma once
#include "point_policy.hpp"
#include <array>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <string_view>

namespace navtrial {
using namespace ml08::nav_policy;
namespace fs = std::filesystem;
using I = std::int64_t;
struct Reader {
    std::ifstream file;
    std::string line;
    std::string_view rest;
    Reader(const fs::path& p, std::string_view header) : file(p) {
        check(std::getline(file, line) && line == header, "wrong projected schema");
    }
    bool next() {
        check(rest.empty(), "extra fields");
        if (!std::getline(file, line)) { check(file.eof(), "read error"); return false; }
        rest = line;
        return true;
    }
    std::string_view token() {
        auto p = rest.find(',');
        auto v = rest.substr(0, p);
        if (p == rest.npos) rest = {};
        else rest.remove_prefix(p + 1);
        return v;
    }
    template<class T=int> T num() {
        auto raw = token();
        if constexpr (std::is_floating_point_v<T>) {
            if (raw.empty() || raw == "nan") return missing;
        }
        T n{};
        auto result = std::from_chars(raw.data(), raw.data() + raw.size(), n);
        check(result.ec == std::errc{} && result.ptr == raw.end(), "invalid numeric field");
        return n;
    }
};
inline std::ofstream output(const fs::path& p) {
    check(!fs::exists(p), "do not overwrite");
    std::ofstream s;
    s.exceptions(std::ios::badbit | std::ios::failbit);
    s.open(p);
    s << std::setprecision(17);
    return s;
}
inline void verify(bool ok, const char* key, int date) {
    if (!ok) throw std::runtime_error(std::string(key) + " disagreement on " + std::to_string(date));
}
inline bool same(double x, double y) { return x == y || (std::isnan(x) && std::isnan(y)); }
constexpr auto choice_header =
    "window,date,code,board,local,version,base,known,lag,anchor,point,reason,n,q,qh,mae,carry_mae,a_prior,a_median,"
    "risk,ready,answer,simple_ready,simple,can_carry,verified,lo,hi,hlo,hhi,"
    "b_k,b_avg,b_q,b_r,c_k,c_avg,c_q,c_r,seq";
inline std::string window(char tag, int d) {
    if (tag == 'H' && d >= 20240101 && d <= 20241231) return "H24";
    if (tag == 'E' && d >= 20210101 && d <= 20231229) return "E21";
    if (tag == 'D' && d >= 20250101 && d <= 20261225) return "D25";
    if (tag == 'S' && d >= 20170101 && d <= 20171231) return "S17";
    if (tag == 'S' && d >= 20180101 && d <= 20201231) return "S18";
    return {};
}
struct Mask { int k{}, avg{}, q{}, risk{}; };
struct Decision {
    int date{}, code{}, board{}, local{};
    std::string version;
    int base{};
    Clock known{};
    int lag{};
    double anchor{}, point{};
    std::string reason;
    Summary s;
    double risk{};
    bool ready{}, answer{}, simple_ready{}, simple{}, carry{}, verified{};
    std::array<Mask,2> masks{};
    std::string state;
    double realized{missing};
    int seq{};
};
inline void emit(std::ostream& f, char tag, const Decision& x) {
    f << window(tag, x.date) << ',' << x.date << ',' << std::setw(6) << std::setfill('0') << x.code
      << ',' << x.board << ',' << x.local << ',' << x.version << ',' << x.base << ',' << x.known << ',' << x.lag
      << ',' << x.anchor << ',' << x.point << ',' << x.reason << ',' << x.s.n << ',' << x.s.q << ',' << x.s.qh
      << ',' << x.s.avg << ',' << x.s.carry << ',' << x.s.previous << ',' << x.s.median << ',' << x.risk
      << ',' << x.ready << ',' << x.answer << ',' << x.simple_ready << ',' << x.simple << ',' << x.carry
      << ',' << x.verified << ',' << x.s.low << ',' << x.s.high << ',' << x.s.carry_low << ',' << x.s.carry_high;
    for (auto& m : x.masks) f << ',' << m.k << ',' << m.avg << ',' << m.q << ',' << m.risk;
    f << ',' << x.seq << '\n';
}
inline void rank(std::vector<Decision*> group, int scope) {
    const int k = std::count_if(group.begin(), group.end(), [](auto x) { return x->answer; });
    for (auto x : group) x->masks.at(scope).k = k;
    if (!k) return;
    auto pick = [&](auto value, int Mask::*take) {
        std::sort(group.begin(), group.end(), [&](auto x, auto y) {
            return std::pair(value(x), x->code) < std::pair(value(y), y->code);
        });
        for (int i = 0; i < k; ++i) group[i]->masks[scope].*take = 1;
    };
    pick([](auto x) { return x->s.avg; }, &Mask::avg);
    pick([](auto x) { return x->s.q; }, &Mask::q);
    pick([](auto x) { return x->risk; }, &Mask::risk);
}
} // namespace navtrial
