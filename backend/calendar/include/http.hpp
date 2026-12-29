#pragma once
#include <cstdint>
#include <string>

namespace jkc::calendar {
struct Raw {std::string url,body; std::int64_t fetched_ms;};
std::int64_t clock_ms();
Raw request(int year,bool shanghai);
}
