#pragma once
#include "calendar.hpp"
#include "jkc/db.hpp"
#include <functional>
namespace jkc::calendar {
using Fetch=std::function<Raw(int,bool)>;
using Clock=std::function<Millis()>;
// Starts a short ownership check on the host worker and returns the final
// verification callback. Keep its transaction alive through the calendar COMMIT.
using Verification=std::function<void()>;
using Guard=std::function<Verification(Connection&)>;
struct Bundle {
    Json doc;
    Raw sh,sz;
};
Json capture(const std::filesystem::path& root,int year,const Fetch& fetch,const Clock& now);
Bundle replay(const std::filesystem::path& root,const std::filesystem::path& evidence,
              int year,const std::string& pin,Millis now);
Json inspect(Pool& pool,const Bundle& src,Millis now,bool install=false,const Guard& guard={});
Json cycle(Pool& pool,const std::filesystem::path& root,const Fetch& fetch,const Clock& now,
           const Guard& guard={});
Json configured_cycle(const Guard& guard={});
} // namespace jkc::calendar
