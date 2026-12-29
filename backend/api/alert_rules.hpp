#pragma once
#include "modules.hpp"

namespace jkc::api {
struct AlertCondition {
    struct Predicate {
        std::string name;
        std::string op;
        double value;
    };
    std::vector<Predicate> predicates;
    bool conjunction;
    explicit AlertCondition(const Json&);
    bool matches(const Json& row) const;
};

// Runs a single evaluation against an explicit Beijing timestamp and the
// accepted public generation. No HTTP or environment clock override exists.
void evaluate_at(const Features&,const std::string& stamp,const Board* live);
} // namespace jkc::api
