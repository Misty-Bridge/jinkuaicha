#pragma once
#include "../tick.hpp"

namespace idx::availability {
// Eligibility of the index input only. No estimates, returns, fund information,
// price sign, realized errors, labels or policy outputs enter this function.
tick::Json check(const tick::Path& root, tick::Millis sequence, tick::Millis decision,
                 const std::string& mode,const std::string& requested);
}
