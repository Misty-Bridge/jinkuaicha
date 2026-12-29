#pragma once

#include "jkc/db.hpp"

namespace jkc::archive {
// Both entry points read the roster independently of supplied candidate counts.
Json diagnose(Pool&, const std::string& day);
Json submit(Pool&, const Json& batch);
} // namespace jkc::archive
