#pragma once
#include "jkc/dated_trade.hpp"

namespace jkc::ingest {
// Application, archive and ingestion share one guard for a fund_daily row aliased d.
using jkc::trade::dated_trade_sql;
} // namespace jkc::ingest
