#pragma once
#include "jkc/ingest/queue.hpp"
#include <optional>
#include <string>
namespace jkc::ingest {
struct Context;
struct DayProof {
    std::optional<bool> trading;
    std::string fault;
    std::string upcoming;
    bool ok() const { return trading.has_value() && fault.empty(); }
};
// Uses a previously accepted pair of exchange originals. No source traffic,
// calendar creation, user input, or write authority on any evidence table.
DayProof attest(Connection&,const std::string& day,bool look_ahead=false);
bool permitted(Connection&,const Job&);
void require_day(Connection&,const Job&);
struct PriorEvidence { std::string issue,stamp; };
bool recorded_prior_ok(Connection&,const std::string& day,PriorEvidence* evidence=nullptr,Second stopped=0);
Json month_coverage(Connection&,const std::string&);
void maintain_months(Context&,const Job&,Json&);
} // namespace jkc::ingest
