#pragma once
#include "io.hpp"
#include <calendar_reader.hpp>
#include <map>

namespace idx::delivery {
// Schedule files and independently accepted pins do not come from the event
// producer. Unavailable years have no weekday fallback.
class Markets {
    Path root;
    Ms requested;
    J pins;
    std::string approval;
    mutable std::map<int,jkc::calendar::Calendar> loaded;
    const jkc::calendar::Calendar& get(int year) const;
public:
    Markets(Path working_root,Ms at);
    bool open(const std::string& d) const;
    std::string previous(const std::string& d) const;
    J versions() const;
    const std::string& pin_hash() const {return approval;}
    void confirm(Ms at) const;
};
}
