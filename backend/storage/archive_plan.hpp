#pragma once
#include "proof.hpp"
#include <map>
#include <set>

namespace jkc::archive {
using Codes = std::set<std::string>;

struct Plan {
    std::string day, batch;
    int revision = 1;
    Json records = Json::array();
    Json origin = Json::object();
    Json proof = Json::object();
    Json reasons = Json::object();
    Json excluded = Json::object();
    std::string history_hash;
    Json reviewed = Json::object();
    Json legacy = Json::object();
    Json close = Json::object();
    Codes roster, expected, missing, prior, previous_saved, previous_prices, prices, zeros, pending, nav_only;
    std::string problem;
    std::string fingerprint;
    bool writable() const;
    Json summary() const;
};
Plan load_plan(Connection&, const Json&);
void add_reviewed(Connection&, const Json& packet, Plan&, Json& proofs);
Json preview(Pool&, const Json&);
Json apply_checked(Pool&, const Json&, const std::string&);
void write_verified(Connection&, const Plan&);
} // namespace jkc::archive
