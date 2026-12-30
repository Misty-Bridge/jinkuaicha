#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace timing {
using Count = std::int64_t;
using Real = long double;
using Fields = std::map<std::string, Real>;
struct Row {
    int date{}, code{}, local{}, sign{};
    double m{}, q{}, s0{}, tail{};
    int actual{}, loss{};
};
using Rows = std::span<const Row* const>;
struct Counts {
    Count n{}, k{}, wrong{}, missing{}, wrong_a{}, missing_a{};
    void add(const Row&);
};
struct Interval {
    Real lo{}, hi{};
    void add(Real lower, Real upper);
};
struct Control {
    Count overlap{}, missing_overlap{}, wrong_overlap{};
    Count swapped{}, switched_groups{}, missing_only_a{}, missing_only_c{};
    Count wrong_only_a{}, wrong_only_c{};
    Count at_cut{}, tied{}, picked_tied{};
    Interval any_order, lottery;
    Fields fields(const Counts&) const;
};
struct Aggregate {
    Counts total;
    Count groups{}, zero{}, full{}, mixed_rows{}, mixed_answers{};
    Interval random, when, composition, across_month;
    Real compose_at_lower{}, compose_at_upper{};
    Real compose_at_zero{}, compose_at_one{}, when_at_zero{}, when_at_one{};
    Real across_at_lower{}, across_at_upper{};
    std::array<Control, 3> controls{};
    Fields fields(const Counts& denominator) const;
};
inline constexpr std::array names{"s0", "q", "tail"};
struct Result { Aggregate fund, fund_month; };
using Callback = std::function<void(int code, int month, const Aggregate&, const Counts& pool)>;

// Rows must be unique, sorted by (code, date) and entirely within a single window.
Result analyze(Rows sorted, const Callback& emit_group = {});
bool answers(double m, double q);
void require(bool ok, const char* message);
} // namespace timing
