#pragma once
#include "jkc/ingest/source.hpp"
namespace jkc::ingest {
Json parse_nav(std::string_view bytes, const std::string& code, const std::string& day);
Json save_nav(Connection& db, const Job&, const Json& items);
}
