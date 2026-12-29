#pragma once
#include "jkc/archive.hpp"
#include <chrono>
#include <string_view>

namespace jkc::archive {
std::chrono::year_month_day parse_day(const std::string& day);
std::string sha256(std::string_view bytes);
bool valid_close(const Json& bundle, const std::string& day);
bool in_close(const Json& row, const Json& meta, const std::string& code);
bool valid_proof(const Json& evidence, const Json& bundle, const std::string& code);
Json parse_legacy_evidence(const std::string& packet, const std::string& status,
                           const std::string& day);
} // namespace jkc::archive
