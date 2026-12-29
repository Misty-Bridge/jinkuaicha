#pragma once
#include "service.hpp"
#include <map>

namespace jkc::api {
struct Fund {
    Json data;
    std::string encoded;
    bool lof;
    bool etf;
};
struct Visibility {
    std::string token;
    std::string date;
    long long since=0;
    long long before=0;
    std::chrono::steady_clock::time_point created{};
};
struct Board {
    Visibility visibility;
    std::map<std::string,Fund> funds;
    Json meta;
    const Fund& find(const std::string& code) const;
};

// Only public, identity-independent values are cached. Searches, permission
// checks, watchlists and API responses are never retained.
class Market {
    Pool& pool_;
    std::mutex mutex_;
    std::shared_ptr<const Board> board_;
    std::chrono::steady_clock::time_point expires_{};
public:
    explicit Market(Pool& pool):pool_(pool){}
    std::shared_ptr<const Board> snapshot();
    void invalidate();
    Pool& pool() const { return pool_; }
};

using PublicMarket = std::shared_ptr<Market>;
const Json& field(const Json&,const char* key);
bool positive(const Json&);
bool finite_number(const Json&);
Json rounded(double value,int precision=4);
Json premium(const Json& price,const Json& nav);
bool stored_price(const Json& row);
long long clock_us(std::string_view stamp,std::string_view day);
Json chart(Pool&,const std::string& code,int days);
Json holdings(Pool&,const std::string& code);
Json profit(const Request&,const Json& fund);
Json estimate(Pool&,const Json& fund);
void register_funds(Server&,const PublicMarket&,Pool* identity);
void register_details(Server&,const PublicMarket&);
void register_stream(Server&,const PublicMarket&);
} // namespace jkc::api
