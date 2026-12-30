#pragma once
#include "budget.hpp"
#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <tuple>

namespace delayed {
enum class Policy { z,tail,mix };
struct Item {int code,sign; double score;};
struct Day {
    int date;
    Count eligible=0;
    std::vector<Item> proposals;
};
struct Trace {
    std::vector<State> steps;
    std::map<Key,Outcome> after_settlement;
    std::map<Key,Outcome> at_close;
    Totals final;
    std::string journal;
    Seal seal;
};
using Lookup=std::function<Outcome(Key)>;
bool proposes(Policy,int sign,double score);
void order(Day&, Policy);
Trace simulate(const std::vector<Day>& days,Parameters spec,const Lookup&);
struct Demand {
    int date;
    Count n,c_before,c_eventual,A,B,required;
};
struct Profile {
    std::vector<Demand> rows;
    std::size_t tight=0,hindsight=0,lag=0;
    Count initial=0,minimum_post=0,max_gap=0;
};
Profile requirement(const std::vector<Day>& days,const Trace& full,Rate rate={});
struct PairBounds {
    Count both=0,unknown_common=0,exclusive_a=0,exclusive_b=0;
    Count known_error_delta=0,lo_units=0,hi_units=0;
    std::optional<long double> accuracy_lo,accuracy_hi;
};
PairBounds contrast(const Trace& a,const Trace& b,Rate rate={});
} // namespace delayed
