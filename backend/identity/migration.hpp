#pragma once
#include "jkc/db.hpp"

namespace jkc::identity {
enum class ImportMode { check, apply, seal };
// The input is a single, complete legacy projection. All changes apply only to
// an unserved, dedicated staging database. Output is aggregate inventory only.
Json stage(Pool&, Json input, ImportMode, std::string_view expected, unsigned generation);
} // namespace jkc::identity
