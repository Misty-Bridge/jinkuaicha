#pragma once
#include "jkc/ingest/basic.hpp"
#include "jkc/ingest/queue.hpp"
#include <array>
#include <atomic>
#include <functional>
#include <optional>
#include <string_view>

namespace jkc::ingest {
enum class Feed {
    quote, basic, fee, holdings, nav, history, adjusted_history, history_fallback,
    scan_sz, scan_sh, scan_sh_alt, probe,
    verify_sh, verify_sz, verify_extra, verify_extra_alt, assets
};

// Public feeds only. Test adapters supply literal response bytes and a clock,
// never an alternate production URL or credentials.
struct Source {
    virtual ~Source() = default;
    virtual std::string get(Feed, std::string_view key, int timeout_ms) = 0;
    virtual void pause(int ms) = 0;
    bool blocked(Feed,Second now) const;
    void resume_limits(Pool&,Second now);
    void refuse(Pool&,Feed,Second now,Second interval,const Job&);
private:
    std::array<std::atomic<Second>,4> until_{};
};
struct PublicSource final : Source {
    PublicSource();
    ~PublicSource() override;
    std::string get(Feed, std::string_view key, int timeout_ms) override;
    void pause(int ms) override;
};

struct FeedError : std::runtime_error {
    Second retry_after;
    explicit FeedError(const char* code,Second delay=0) : std::runtime_error(code),retry_after(delay) {}
};

struct Context {
    Pool& pool;
    Source& source;
    Clock now;
    std::function<bool()> stopping = []{return false;};
    std::function<bool()> may_receive = []{return true;};
    std::string fetch(const Job&, Feed, std::string_view key, int timeout_ms=10000) const;
    void heartbeat(const Job&) const;
};

Json strict_json(std::string_view bytes);
std::optional<double> decimal(std::string_view raw);
std::optional<double> numeric(const Json& value);
std::string fixed_decimal(std::string_view value, int precision, int scale);
std::string status(std::string_view text, std::string_view direction);
std::vector<std::string_view> split(std::string_view text, char delim);
std::string market_symbol(std::string_view code);
Json inspect_info(Pool&,const std::string& day,const std::vector<std::string>& codes);
Outcome run_realtime(Context&, const Job&);
Outcome run_roster(Context&, const Job&);
Outcome run_info(Context&, const Job&);
Outcome run_scan(Context&, const Job&);
Outcome run_nav(Context&, const Job&);
Outcome run_history(Context&, const Job&);
Outcome run_zero(Context&, const Job&);
Outcome run_estimate(Context&, const Job&);
Outcome run_archive(Context&, const Job&);
Outcome run_maintenance(Context&, const Job&);
} // namespace jkc::ingest
