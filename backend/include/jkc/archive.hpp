#pragma once

#include "jkc/db.hpp"
#include <cstdint>
#include <functional>

namespace jkc::archive {
// Both entry points read the roster independently of supplied candidate counts.
Json diagnose(Pool&, const std::string& day);
// The caller owns a new transaction, and must acknowledge the job and its
// attempt in this same transaction. Never separate archive writes from finish.
Json submit_leased(Connection& db, const std::string& day, std::int64_t job_id, int attempt,
                   const std::function<std::int64_t()>& now);
} // namespace jkc::archive
