#pragma once
#include "jkc/ingest/source.hpp"

namespace jkc::ingest {
Json parse_fee(std::string_view bytes);
Json parse_holdings(std::string_view bytes, const std::string& day);
Json basic_fields(const Basic&,const std::string& day);
} // namespace jkc::ingest
