#pragma once
#include "service.hpp"
#include <chrono>
#include <map>
#include <mutex>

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
    std::string releases;
    // Coalesce receipt checks for the same committed PG snapshot.
    mutable std::mutex validation;
    mutable std::string confirmed;
    const Fund& find(const std::string& code) const;
    bool current() const noexcept;
};

// Only public, identity-independent values are cached. Searches, permission
// checks, watchlists and API responses are never retained.
class Market {
    Pool& pool_;
    std::mutex mutex_;
    std::shared_ptr<const Board> board_;
    std::chrono::steady_clock::time_point expires_{};
    std::shared_ptr<const Board> cached();
    bool confirm(const Board& board);
    void discard(const Board& board);
public:
    explicit Market(Pool& pool);
    // Retry a read if a clock boundary passed while selecting or encoding
    // rows. Never publish the completed response from the previous window.
    template<class Render> void respond(Render render) {
        for (int i=0;i<2;++i) {
            const auto board=cached();
            render(board);
            if (confirm(*board)) return;
            discard(*board);
        }
        throw Error(503,"行情时段已切换，请重试");
    }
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
const std::string& release_pin();
void validate_calendar_policy();
std::string market_day(Connection&,const std::string& expected_today={});
Json chart(Pool&,const std::string& code,int days,const std::string& day);
Json holdings(Pool&,const std::string& code,const std::string& day);
Json profit(const Request&,const Json& fund);
Json estimate(Pool&,const Json& fund);
void register_funds(Server&,const PublicMarket&,Pool* identity);
void register_details(Server&,const PublicMarket&);
void register_stream(Server&,const PublicMarket&);
} // namespace jkc::api
