#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace exchange {
using I = std::int64_t;
using Real = long double;
struct Cell {
    int date{}, code{}, board{}, local{}, a{};
    int loss{-1};
    std::array<I, 2> h{};
};
struct Group {
    I n{}, missing{}, errors{}, covered{}, unknown_covered{};
    I weight{}, bad_weight{}, missing_weight{};
};
struct Summary {
    std::array<Group, 2> by_answer{};
    I largest{};
    std::set<int> all_funds, all_days, funds, days, board_days;
    void add(const Cell& r, I h);
    void merge(const Summary& s);
    I rectangles() const;
    I low() const;
    I high() const;
};
struct Frame {
    Summary whole;
    I months{}, eligible{}, active{}, positive{}, negative{}, uncertain{};
    Real equal_lo{}, equal_hi{};
    void include(const Summary& month);
    std::map<std::string, Real> fields() const;
};
using BoardMonths = std::map<int, std::array<Summary, 3>>;
// Scope 0 covers local funds, scope 1 includes the entire frozen roster.
I compute(std::span<Cell> cells, int scope);
BoardMonths months(std::span<const Cell> cells, int scope, int from_year, int to_year);
void check(bool ok, const char* message);
} // namespace exchange
