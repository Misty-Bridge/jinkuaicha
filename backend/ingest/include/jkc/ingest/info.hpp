#pragma once
#include "jkc/ingest/source.hpp"

namespace jkc::ingest {
Json parse_fee(std::string_view bytes,std::string_view expected={});
Json parse_holdings(std::string_view bytes,const std::string& day,std::string_view expected={});
Json basic_fields(const Basic&,const std::string& day);
} // namespace jkc::ingest
