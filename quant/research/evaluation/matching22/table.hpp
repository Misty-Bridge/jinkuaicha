#pragma once

#include "exact.hpp"

#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <vector>

namespace m22 {
namespace fs = std::filesystem;

inline bool digits_only(const std::string& s) {
    return !s.empty() && s.find_first_not_of("0123456789") == std::string::npos;
}

inline int bit(const std::string& s) {
    require(s == "0" || s == "1", "expected 0 or 1");
    return s == "1";
}

// This format deliberately accepts only unquoted, comma-separated single-line tokens.
// No tolerance for missing columns, non-ASCII delimiters or multiple header definitions.
class Table {
    using Row = std::vector<std::string>;
    std::ifstream input_;
    std::map<std::string,int,std::less<>> header_;
    Row values_;
    std::string name_;
    std::size_t line_ = 0;
    bool read() {
        std::string line;
        if (!std::getline(input_, line)) {
            require(input_.eof() && !input_.bad(), name_ + " I/O error");
            return false;
        }
        ++line_;
        if (line.ends_with('\r')) line.pop_back();
        require(!line.empty() && line.size() < 65536 && line.find('"') == line.npos &&
            std::all_of(line.begin(), line.end(), [](unsigned char ch) {return ch >= 32 && ch < 127;}),
            where() + " bad plain CSV line");
        values_.clear();
        std::size_t p = 0;
        for (;;) {
            std::size_t q = line.find(',',p);
            values_.push_back(line.substr(p,q-p));
            if (q == line.npos) break;
            p = q+1;
        }
        return true;
    }
public:
    explicit Table(const fs::path& path) : input_(path), name_(path.filename().string()) {
        require(input_ && read(), name_ + " input unavailable");
        for (const auto& key : values_) {
            const int n = static_cast<int>(header_.size());
            require(!key.empty() && header_.emplace(key,n).second, name_ + " invalid header");
        }
    }
    bool next() {
        if (!read()) return false;
        require(values_.size()==header_.size(), where()+" column count");
        return true;
    }
    std::string where() const { return name_ + " line " + std::to_string(line_); }
    const std::string& operator()(std::string_view key) const {
        const auto it=header_.find(key);
        if (it==header_.end()) throw std::runtime_error(name_+" missing field "+std::string(key));
        return values_.at(it->second);
    }
    int i(std::string_view key) const {return integer((*this)(key));}
    int b(std::string_view key) const {return bit((*this)(key));}
};

inline std::ofstream create_output(const fs::path& path) {
    require(!fs::exists(path), "refusing to replace " + path.filename().string());
    std::ofstream f;
    f.exceptions(std::ios::failbit|std::ios::badbit);
    f.open(path, std::ios::binary);
    return f;
}
} // namespace m22
