#pragma once

#include "jkc/db.hpp"
#include <functional>

namespace jkc::identity {
// Ambiguous outcomes never cause automatic resends. Only pre-envelope
// transport failures may queue a retry. Acceptance is not inbox delivery.
enum class MailResult { idle, accepted, offline, unknown, rejected, exhausted };
using MailSender=std::function<MailResult(const std::string& recipient, bool verification,
                                          const std::string& one_time_token)>;
MailResult deliver_one(Pool&, int daily_attempt_limit, const MailSender&);
std::string verification_message(const std::string& sender,const std::string& recipient,
                                 bool verify,const std::string& proof);
} // namespace jkc::identity
