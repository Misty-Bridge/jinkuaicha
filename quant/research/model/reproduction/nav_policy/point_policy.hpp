#pragma once

// Standalone point-only policy. Include this directory and its parent on the
// include path. No traded prices or disclosed portfolios are accepted.
#include "selective/selective.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace ml08::nav_policy {
using Clock = std::int64_t; // YYYYMMDDhhmmss, Asia/Shanghai
constexpr auto missing = std::numeric_limits<double>::quiet_NaN();
inline bool positive(double x) { return std::isfinite(x) && x > 0; }
inline double bps(double a, double b) {
    if (!positive(a) || !positive(b)) throw std::invalid_argument("nonpositive point");
    return 10000. * std::log(a / b);
}
inline void check(bool ok, const char* reason) {
    if (!ok) throw std::invalid_argument(reason);
}
inline bool passes(double avg, double carry, double prior_median) {
    return std::isfinite(avg) && avg >= 0 && std::isfinite(carry) && carry >= 0 &&
           std::isfinite(prior_median) && prior_median >= 0 && avg < carry && avg <= prior_median;
}
enum class Evidence { unknown, scenario, verified };
struct Pair {
    Clock decision{}, visible{};
    double estimate{}, anchor{}, realized{};
    std::string version;
    Evidence evidence{Evidence::unknown}; // first release and unit evidence
};
struct Frozen {
    Clock asof{}, release{}, until{}, anchor_known{};
    std::string model_version;
    double estimate{}, anchor{};
    bool trading_anchor{}, not_stale{}, units_verified{}, clock_verified{}, accepted_model{};
};
struct Summary {
    int n{}, previous{};
    Clock first{}, last{}, revealed{};
    double q = missing, qh = missing, avg = missing, carry = missing, median = missing;
    double low = missing, high = missing, carry_low = missing, carry_high = missing;
};
struct Answer {
    enum class Action { no_point, confirmed_only, estimate };
    Action action{Action::no_point};
    std::string status;
    // Populated only for an accepted point. A rejected internal projection is
    // never returned. The caller renders confirmed NAV with its original date.
    double value = missing, lower = missing, upper = missing;
};

class Rolling {
    struct Error { Clock decision, known; double signed_bp, anchor_bp; };
    std::deque<Error> pairs_;
    std::deque<double> prior_;
    std::set<Clock> contributed_;
    Clock last_score_{}, last_release_{};
    Clock now_{}, prepared_{};
    double prepared_mean_{missing};
    const Evidence mode_;
public:
    explicit Rolling(Evidence mode = Evidence::verified) : mode_(mode) {
        check(mode != Evidence::unknown, "unknown history");
    }
    bool verified() const { return mode_ == Evidence::verified; }
    // One instance per fund and 15:05 clock. The caller supplies only finalized
    // first releases with matching units, ordered by actual visibility.
    bool reveal(const Pair& p, Clock now) {
        check(p.evidence == mode_, "history evidence");
        check(selective::detail::clock(p.decision) && selective::detail::clock(p.visible) &&
              selective::detail::clock(now) && p.decision % 1000000 == 150500 && p.visible > p.decision &&
              p.visible <= now && now > last_score_ && now >= now_, "release clock");
        check(p.visible >= last_release_ && !p.version.empty(), "out of order or unversioned");
        const double e = bps(p.realized, p.estimate), h = bps(p.anchor, p.realized);
        check(std::isfinite(e) && std::isfinite(h), "nonfinite pair");
        now_ = now;
        last_release_ = p.visible;
        if (!contributed_.insert(p.decision).second) return false;
        prepared_ = 0;
        pairs_.push_back({p.decision, p.visible, e, h});
        if (pairs_.size() > 126) pairs_.pop_front();
        return true;
    }
    Summary before(Clock now) {
        check(selective::detail::clock(now) && now % 1000000 == 150500 &&
              now > last_score_ && now >= now_, "decision clock");
        Summary s;
        s.n = int(pairs_.size());
        s.previous = int(prior_.size());
        s.median = selective::median({prior_.begin(), prior_.end()});
        if (!pairs_.empty()) {
            s.first = pairs_.front().decision;
            s.last = pairs_.back().decision;
            s.revealed = pairs_.back().known;
        }
        prepared_ = 0;
        if (s.n < 60) {
            prepared_ = now;
            prepared_mean_ = missing;
            return s;
        }
        std::vector<double> e, h;
        std::vector<selective::Sample> paired;
        e.reserve(s.n); h.reserve(s.n); paired.reserve(s.n);
        for (auto& x : pairs_) {
            check(x.known <= now, "future pair");
            e.push_back(x.signed_bp);
            h.push_back(-x.anchor_bp);
            paired.push_back({x.decision, x.known, std::abs(x.signed_bp), std::abs(x.anchor_bp), {}});
        }
        const auto reference = selective::calibrate_pair(std::move(paired), now);
        check(reference.status == "ok" && reference.n == s.n, "calibration");
        s.q = reference.q;
        s.qh = reference.qH;
        std::sort(e.begin(), e.end());
        std::sort(h.begin(), h.end());
        s.avg = 0;
        s.carry = 0;
        for (double x : e) s.avg += std::abs(x) / s.n;
        for (double x : h) s.carry += std::abs(x) / s.n;
        const auto lo = (5 * s.n + 99) / 100 - 1;
        const auto hi = (95 * s.n + 99) / 100 - 1;
        s.low = e[lo]; s.high = e[hi];
        s.carry_low = h[lo]; s.carry_high = h[hi];
        prepared_ = now;
        prepared_mean_ = s.avg;
        return s;
    }
    // Store one a per valid internal point, including voluntary abstentions.
    // This operation must follow the decision. Repeated dates are disallowed.
    void close_day(Clock now, bool valid_internal_point) {
        check(now > last_score_ && now >= now_ && now % 1000000 == 150500, "duplicate or old day");
        check(prepared_ == now, "missing or stale summary");
        if (valid_internal_point && std::isfinite(prepared_mean_)) {
            prior_.push_back(prepared_mean_);
            if (prior_.size() > 126) prior_.pop_front();
        }
        last_score_ = now_ = now;
    }
};

inline const char* unusable(const Frozen& f) {
    if (!f.clock_verified || !positive(f.anchor) || !selective::detail::clock(f.anchor_known) || f.anchor_known > f.asof)
        return "unverified_anchor";
    if (!f.units_verified) return "unit_review";
    if (!f.trading_anchor || !f.not_stale) return "anchor_unusable";
    if (!f.accepted_model || f.model_version.empty() || !selective::detail::clock(f.release) ||
        !selective::detail::clock(f.until) || f.release > f.asof ||
        f.asof >= f.until || !positive(f.estimate)) return "unavailable_model";
    return nullptr;
}

inline Answer point_only(const Frozen& f, Rolling& history) {
    const auto s = history.before(f.asof);
    const auto* reason = history.verified() ? unusable(f) : "unverified_history";
    Answer out;
    if (f.clock_verified && selective::detail::clock(f.anchor_known) &&
        f.anchor_known <= f.asof && positive(f.anchor)) {
        out.action = Answer::Action::confirmed_only;
    }
    if (reason) out.status = reason;
    else if (s.n < 60 || s.previous < 60) out.status = "history_short";
    else if (!(s.avg < s.carry)) out.status = "anchor_limit";
    else if (!passes(s.avg, s.carry, s.median)) out.status = "median_limit";
    else {
        const double lo = f.estimate * std::exp(s.low / 10000.);
        const double hi = f.estimate * std::exp(s.high / 10000.);
        if (!positive(lo) || !positive(hi) || hi < lo) out.status = "invalid_interval";
        else out = {Answer::Action::estimate, "ok", f.estimate, lo, hi};
    }
    history.close_day(f.asof, reason == nullptr);
    return out;
}
} // namespace ml08::nav_policy
