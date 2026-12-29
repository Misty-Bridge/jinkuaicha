#pragma once

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace jkc::ingest {

bool valid_code(std::string_view code) noexcept;
std::string fund_market(std::string_view code);
bool iso_day(std::string_view day) noexcept;
std::string trim(std::string_view text);
std::string plain_text(std::string_view html);
std::string decode_page(std::string_view bytes, bool prefer_gbk = false);
std::string sha256(std::string_view bytes);
using Table = std::vector<std::vector<std::string>>;
std::vector<Table> tables(std::string_view html);

struct Basic {
    std::string code, name, source, raw_hash;
    std::map<std::string, std::string> fields;
};

Basic parse_basic(std::string_view code, std::string_view category, std::string_view bytes);

} // namespace jkc::ingest
