#pragma once
#include "jkc/ingest/source.hpp"
#include <set>

namespace jkc::ingest {
struct Roster {
    std::set<std::string> all,eligible,active;
    std::size_t absent_categories{};
};
Roster observe(Context&,const Job&);
struct QuoteReview {
    Json quotes=Json::object();
    Json meta=Json::object();
    std::string reason;
    bool accepted() const {return reason.empty();}
};
Json qt_rows(std::string_view bytes,const std::set<std::string>& requested);
QuoteReview review_quotes(const Job&,const Roster&,Json raw,Second generated,Second now);
std::string prior_conflict(const QuoteReview&,const Json& prior_quotes,const Json& prior_meta);
bool traded(const Json&);
} // namespace jkc::ingest
