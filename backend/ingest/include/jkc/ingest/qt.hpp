#pragma once
#include "jkc/ingest/source.hpp"
#include <cstdint>
#include <optional>

namespace jkc::ingest {
// Wire field 35 is a price/lots/yuan triple. Field 37 is in 10,000 yuan.
// Keep the units separate, including when the coarser field is rounded to 0.
struct QtTrade {
    std::optional<double> price, open, high, low;
    std::optional<std::int64_t> lots;
    std::optional<std::string> yuan, wan;
    std::string amount_source = "missing";
    std::optional<std::int64_t> fen;
    Json amount() const;
};
QtTrade qt_trade(const std::vector<std::string_view>& fields);
bool in_ohlc_range(double close,std::optional<double> open,std::optional<double> high,
                   std::optional<double> low);
bool small_qt_trade(double close,std::optional<double> open,std::optional<double> high,
                    std::int64_t lots);
} // namespace jkc::ingest
