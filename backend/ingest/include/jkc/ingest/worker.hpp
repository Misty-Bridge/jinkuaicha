#pragma once
#include "jkc/ingest/source.hpp"

namespace jkc::ingest {
using ReceiptSink = std::function<void(const Json&)>;

// Production uses the same dispatch and fencing as the offline harness.
Json execute_claim(Context& ctx,const Job& job);
Json inspect_startup(Pool&,const std::string& day,bool archives=true);
Json worker_status(Pool&,const std::string& day);
Json read_plan(Pool&,const std::string& day);
Json parse_slow_summary(std::string_view input,Second now);
void validate_writer(Pool&,bool archives=true);
// The CLI keeps this pool alive for the complete lifetime of one writer.
std::string enter_writer(Pool&);
enum class WriterState { held, busy, unknown, lost, scope, legacy };
WriterState probe_writer(Pool&,const std::string& claim,bool archives=true);
void supervise(Context&,const ReceiptSink&,const std::string& epoch={},bool archives=true);
} // namespace jkc::ingest
