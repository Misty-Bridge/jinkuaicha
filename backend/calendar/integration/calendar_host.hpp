#pragma once
#include "jkc/ingest/source.hpp"
#include "registry.hpp"
namespace jkc::ingest {
// Optional connector for the existing daily maintenance task.
jkc::calendar::Guard calendar_guard(Context&,const Job&);
bool check_exchange_calendar(Context&,const Job&,Json& receipt);
}
