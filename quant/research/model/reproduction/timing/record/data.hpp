#pragma once
#include "record.hpp"
#include <filesystem>
#include <fstream>
#include <ostream>
#include <set>

namespace record {
namespace fs = std::filesystem;
struct Window {
    std::map<std::pair<int, int>, Row> rows;
    std::set<int> days;
    Starts draws;
};
using All = std::map<std::string, Window>;
All design(const fs::path&);
void lock(const fs::path&, const All&);
void attach(const fs::path&, All&);
void report(const fs::path&, const All&);
} // namespace record
