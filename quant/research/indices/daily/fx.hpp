#pragma once
#include "io.hpp"

namespace idx::delivery::fed {
inline constexpr char url[]="https://www.federalreserve.gov/releases/h10/current/";
struct Reply {
    long status{};
    Ms retry_after_ms{};
    std::string bytes;
    int transport_code{};
};
using Fetch=std::function<Reply()>;
Reply online();
J extract(const std::string& body,Ms observed);
J run(const Path& root,bool update,const Fetch& fetch,const Clock& wall);
}
