#pragma once
#include "io.hpp"
namespace idx::delivery {
// All operations evaluate the live wall clock. Only the test driver supplies
// an isolated clock. No service flag exposes backdated or synthetic inputs.
J execute(const Path& root,const std::string& op,const std::string& arg,const Clock& clock);
// Single trusted-origin handoff. Upstream owns the sequence and proof clocks.
inline constexpr std::size_t max_batch=192*1024;
J deliver(const Path& root,std::string_view bytes,const Clock& clock);
}
