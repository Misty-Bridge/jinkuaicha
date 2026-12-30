#pragma once
#include "jkc/ingest/estimate.hpp"
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace idx::tick {
using Json = jkc::Json;
using Millis = std::int64_t;
using Wall = std::function<Millis()>;
using Path = std::filesystem::path;
inline constexpr char version[]="ml10.tick.v1";
inline constexpr int freshness_ms=120000;
inline constexpr int max_symbols=48;
inline constexpr int timeout_ms=7500;
Millis now_ms();
std::string timestamp(Millis t);
std::vector<std::string> symbols(const std::string& ids);
Json evaluate(const Json& meta, const std::string& raw, Millis decision);
Json capture(const Path& root,const std::string& ids,jkc::ingest::Source& source,const Wall& wall,bool closing=false);
Json read(const Path& root,Millis sequence,Millis decision);
}
