#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace jkc::ingest {
using Second = std::int64_t; // Unix, UTC. All slots use seconds since midnight in Shanghai.
constexpr int at(int hour, int minute = 0, int second = 0) {
    return (hour*60+minute)*60+second;
}
Second midnight(std::string_view day);
std::string day_of(Second now);
int second_of(Second now);
std::string iso_time(Second now);
Second parse_time(std::string_view value);
Second quote_time(std::string_view raw);
bool quote_source_window(int sec);
bool meets95(std::size_t valid, std::size_t expected);

struct Plan {
    std::string kind;
    std::string day;
    int slot{};
    Second due{};
    Second deadline{}; // exclusive, no new observation at or after this point
    int budget{};
};
struct Job : Plan {
    std::int64_t id{};
    int attempt{};
    std::string writer_epoch;
    bool archive_enabled = true;
    std::string batch_id() const;
};
std::vector<Plan> plan_day(const std::string& day, std::optional<bool> trading);
std::optional<Second> next_retry(const Job&, Second now);

struct InfoPick {
    std::string code;
    std::string lane;
};
std::vector<InfoPick> info_rotation(std::vector<std::string> roster,
    const std::string& cursor, const std::vector<std::string>& urgent,
    const std::vector<std::string>& failed, std::size_t cap = 300);
} // namespace jkc::ingest
