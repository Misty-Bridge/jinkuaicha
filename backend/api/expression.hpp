#pragma once
#include "jkc/db.hpp"
#include <memory>
#include <utility>

namespace jkc::api {

// Parsed once per batch. This is a numeric language over a fixed projection,
// without access to system services, attributes, SQL or user-provided code.
class FormulaProgram {
    struct Impl;
    std::shared_ptr<const Impl> impl_;
public:
    using Definitions=std::vector<std::pair<std::string,std::string>>;
    explicit FormulaProgram(const Definitions&);
    Json evaluate(const Json& row) const;
};

} // namespace jkc::api
