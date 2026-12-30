#pragma once
#include "daily.hpp"
#include "markets.hpp"
#include <map>
#include <vector>

namespace idx::delivery {
std::string iso(const std::string& day);
std::string ymd(Ms stamp);
std::string slot_time(Ms stamp);
std::string base_id(const std::string& label);
long double level(const std::string& text);

struct Policy {
    Path root,x;
    Markets calendar;
    std::string source,series,digest_id,identity;
    std::map<std::string,std::string> kinds;
    std::vector<std::string> ids;
    Ms expires{};
    bool display{};
    Policy(const Path& home,Ms clock);
    void verify(Ms at) const;
    void observe(const J& batch,Ms seq,Ms received) const;
    std::string validate(const J& item,Ms received) const;
};

struct Head {
    Ms seq{};
    std::string sha;
    bool operator==(const Head&)const=default;
};
struct Quote {
    J item;
    Ms observed{},checked{};
    std::string receipt;
};
struct Ledger {
    const Policy& grant;
    Clock wall;
    Ms started;
    Head head;
    J state;
    std::map<Ms,J> cache;
    Ledger(const Policy& policy,Clock clock,Ms start);
    Head committed()const;
    void active(Ms at)const;
    J import();
    Quote lookup(const std::string& key);
    J snapshot(const std::string& slot);
    J training(const std::string& end);
};
}
