#pragma once
#include "jkc/ingest/source.hpp"
#include <map>
#include <set>

namespace jkc::ingest {
struct AssetQuote {
    double price{}, change_pct{};
    Second at{};
    std::string digest;
    Json closing=nullptr;
};
using AssetSet = std::map<std::string,AssetQuote>;
struct Position {
    std::string code, name, symbol;
    double weight{};
};
struct Basis {
    std::string code, report, nav_date, index;
    bool proxy=false;
    double nav{};
    std::vector<Position> positions;
};
std::string asset_symbol(std::string_view code);
bool current_asset(std::string_view symbol,Second stamp,Second now);
AssetSet parse_assets(const std::string& raw,const std::set<std::string>& requested,Second now);
std::optional<Json> calculate_estimate(const Basis&,const AssetSet&);
int checkpoint(int slot);
} // namespace jkc::ingest
