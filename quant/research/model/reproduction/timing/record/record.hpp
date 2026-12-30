#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <vector>
namespace record {
using I = std::int64_t;
using R = long double;
using Fields = std::map<std::string, R>;
void require(bool ok, const char* msg);
R ratio(R a, I n);
struct Row {
    int date{}, code{}, board{}, local{}, side{};
    bool eligible{};
    int n{};
    double m{}, q{}, tail{}, maximum{}, z{};
    bool loaded{}, old{}, strict{};
    struct Match { int n{}, k{}, chosen{}, z_top{}, tail_top{}; };
    std::array<Match, 2> masks{};
    int loss{-1};
    double current{-1};
};
void select(Row& r, std::span<const double> history);
using Slice = std::vector<Row*>;
void rank(Slice board, int scope);

struct Counts {
    I n{}, errors{}, miss{};
    void add(const Row& r);
    void append(Fields& f, const std::string& prefix) const;
    I known() const { return n - miss; }
};
struct Panel {
    I total{}, good{}, insufficient{}, at_cap{}, ties_max{}, ties_z{};
    I records{}, records_and_wrong{}, violations{}, n60{}, n126{};
    R sum_exch{};
    std::array<Counts, 2> picked;
    Counts dropped;
    void add(const Row& r, int side);
    Fields paired() const;
};
struct MatchDay {
    I good{}, allowed{};
    Counts base, trial, both, removed, added;
    void add(const Row& r, int scope, int comparison);
    Fields fields() const;
};
struct Sample {
    I n{};
    R avg{}, lo{}, hi{};
    int valid{}, empty{};
};
using Starts = std::vector<std::vector<int>>;
Sample evaluate(std::span<const R> series, const Starts& blocks);
inline constexpr int length = 20, repeats = 4999;
} // namespace record
