#pragma once
#include "jkc/db.hpp"
#include <stdexcept>
namespace jkc::ingest {
class LegacyActive final : public std::runtime_error {
public:
    LegacyActive():std::runtime_error("cutover_legacy_resumed") {}
};
// Purely negative evidence. No row (including an ACK) can award completion.
// SQL fragment accepts only the internal alias c(stopped_at, legacy_log_id).
const std::string& legacy_predicate();
bool legacy_blocked(Connection&,std::int64_t stopped,std::int64_t watermark);
void registered_legacy_check(Connection&);
} // namespace jkc::ingest
