#pragma once
#include "jkc/ingest/source.hpp"

namespace jkc::ingest {
// observations are immutable, admitted on strict full-body parse only.
Json history_observation(std::string_view body, const std::string& code,
                         Second captured, bool fallback=false);
void store_observation(Connection&, const Json& observation);
bool retain_original(Connection&,const Json& observation,std::string_view body);
void store_original(Connection&,const Json& observation,std::string_view body);
Json verify_import(Pool&, const std::string& day, std::string_view input,
                   const std::optional<std::string>& apply_hash);
bool zero_shape(const Json& previous, const std::string& day);
} // namespace jkc::ingest
