#pragma once
#include "io.hpp"
#include <numeric>
#include <optional>

namespace navtrial {
using V = std::vector<double>;
inline double ratio(double x, I n) { return n ? x / n : missing; }
inline double quantile(const V& sorted, double level) {
    if (sorted.empty()) return missing;
    const double t = (sorted.size() - 1) * level;
    const auto i = std::size_t(t);
    return sorted[i] + (t - i) * (sorted[std::min(i+1, sorted.size()-1)] - sorted[i]);
}
inline double mean(const V& v) { return ratio(std::accumulate(v.begin(), v.end(), 0.), I(v.size())); }
inline bool valid(double v) { return std::isfinite(v); }
inline void keep(V& v, double x) { if (valid(x)) v.push_back(x); }
enum class Method { original, simple, all, carry, mean, quant, risk };
enum class View { own, common, shared, ready, chain };
inline constexpr std::array method_names{"origR","simple","all_ready","anchor","rank_avg","rank_q","rank_r"};
inline constexpr std::array view_names{"answered","common","shared","ready_chain","chain"};
inline bool included(const Decision& x, View v) {
    if (v == View::common) return x.ready && x.simple_ready && x.carry;
    if (v == View::shared) return x.answer && x.simple;
    if (v == View::ready) return x.ready;
    return true;
}
inline bool accepted(const Decision& x, Method p, int scope) {
    auto m = x.masks.at(scope);
    switch (p) {
        case Method::original: return x.answer;
        case Method::simple: return x.simple;
        case Method::all: return x.ready;
        case Method::carry: return x.carry;
        case Method::mean: return m.avg;
        case Method::quant: return m.q;
        case Method::risk: return m.risk;
    }
    throw std::logic_error("policy");
}
inline bool eligible(const Decision& x, Method p) {
    return p == Method::simple ? x.simple_ready : p == Method::carry ? x.carry : x.ready;
}
// Answers are the policy's direct choices. 'anchor' never issues model estimates.
// The fallback in chain views carries forward a confirmed date, without
// presenting that confirmation as a new forecast or a newly calibrated band.
struct Result {
    bool ready{}, answer{}, model{}, fallback{}, shown{}, scored{};
    double err=missing, paired=missing, expected=missing, low=missing, high=missing;
};
inline Result assess(const Decision& x, Method p, int scope, View view) {
    Result z;
    z.ready = eligible(x,p);
    z.answer = accepted(x,p,scope);
    z.model = z.answer && p != Method::carry;
    z.fallback = !z.answer && view != View::own && x.carry;
    z.shown = z.answer || z.fallback;
    z.scored = z.shown && x.state == "ok";
    check(!z.answer || z.ready, "unready selection");
    if (z.scored) {
        const auto e = bps(z.model ? x.point : x.anchor, x.realized);
        z.err = std::abs(e);
        z.paired = std::abs(bps(x.anchor,x.realized));
        z.expected = -e;
        z.low = z.model ? x.s.low : x.s.carry_low;
        z.high = z.model ? x.s.high : x.s.carry_high;
        check(!z.model || (valid(z.low) && valid(z.high)), "missing model band");
    }
    return z;
}
struct Interval {
    I n{}, hit{};
    double span{}, score{};
    void add(const Result& z) {
        if (!valid(z.low) || !valid(z.high)) return;
        check(z.high >= z.low && valid(z.expected), "invalid interval");
        ++n;
        hit += z.low <= z.expected && z.expected <= z.high;
        span += z.high - z.low;
        score += z.high - z.low + 20 * (std::max(0., z.low-z.expected) + std::max(0., z.expected-z.high));
    }
};
constexpr std::array columns{
    "coverage", "model_coverage", "output_coverage", "ready_coverage", "take_given_ready",
    "mae", "median", "p95", "anchor_same_mae", "paired_gain",
    "interval_coverage", "interval_width", "interval_score",
    "diagnostic_coverage", "diagnostic_width", "diagnostic_score",
    "scored_given_output", "refusal_rate", "unavailable_rate", "fallback_rate"
};
using Measures = std::array<double,columns.size()>;
struct Cell {
    I full{}, ready{}, answers{}, model{}, fallback{}, outputs{}, scored{}, absent{}, unit{}, no_anchor{};
    I stale{}, offgrid{}, stamp_unknown{}, label_absent{}, label_unit{}, label_no_anchor{}, no_point{}, short_pairs{};
    I anchor_event_blocked{}, model_event_blocked{}, prior_short{}, no_version{};
    Interval native{}, diagnostic{};
    double sum{}, anchor_sum{};
    V losses;
    void add(const Decision& x, const Result& z, Method p) {
        ++full;
        ready += z.ready; answers += z.answer; model += z.model;
        fallback += z.fallback; outputs += z.shown; scored += z.scored;
        stamp_unknown += !x.verified;
        stale += x.lag > 5 && z.shown;
        offgrid += x.reason == "anchor_off_grid";
        label_absent += x.state == "missing";
        label_unit += x.state == "unit";
        label_no_anchor += x.state == "no_anchor";
        if (p != Method::carry) {
            no_point += !positive(x.point);
            no_version += x.version.empty();
            short_pairs += positive(x.point) && x.s.n < 60;
            prior_short += positive(x.point) && x.s.n >= 60 && !z.ready;
        }
        if (!z.shown) return;
        absent += x.state == "missing";
        unit += x.state == "unit";
        no_anchor += x.state == "no_anchor";
        anchor_event_blocked += !z.model && x.state == "unit";
        model_event_blocked += z.model && x.state == "unit";
        if (!z.scored) return;
        losses.push_back(z.err);
        sum += z.err;
        anchor_sum += z.paired;
        if (z.model) native.add(z);
        diagnostic.add(z);
    }
    Measures values() {
        check(scored + absent + unit + no_anchor == outputs && outputs == answers + fallback &&
              scored == I(losses.size()) && answers <= ready && outputs <= full, "accounting");
        std::sort(losses.begin(), losses.end());
        return {
            ratio(answers,full), ratio(model,full), ratio(outputs,full), ratio(ready,full), ratio(answers,ready),
            ratio(sum,scored), quantile(losses,.5), quantile(losses,.95), ratio(anchor_sum,scored),
            ratio(anchor_sum-sum,scored),
            ratio(native.hit,native.n), ratio(native.span,native.n), ratio(native.score,native.n),
            ratio(diagnostic.hit,diagnostic.n), ratio(diagnostic.span,diagnostic.n),
            ratio(diagnostic.score,diagnostic.n), ratio(scored,outputs), ratio(ready-answers,full),
            ratio(full-ready,full), ratio(fallback,full)
        };
    }
    static void header(std::ostream& t) {
        t << ",full,ready,active_refusal,unavailable,answers,model,fallback,outputs,no_output,scored,unscored"
             ",missing,unit,no_anchor,native_n,diagnostic_n,stale_outputs,offgrid,first_unknown"
             ",label_absent,label_unit,label_no_anchor,no_internal,short_pairs,other_unready,no_version"
             ",anchor_unit,model_unit";
    }
    void print(std::ostream& t) const {
        for (auto n : {full, ready, ready-answers, full-ready, answers, model, fallback, outputs, full-outputs,
                       scored, outputs-scored, absent, unit, no_anchor, native.n, diagnostic.n, stale, offgrid,
                       stamp_unknown, label_absent, label_unit, label_no_anchor, no_point, short_pairs, prior_short,
                       no_version, anchor_event_blocked, model_event_blocked}) t << ',' << n;
    }
};
inline void measure_header(std::ostream& s) { for (auto c : columns) s << ',' << c; }
inline void report(std::ostream& s, const Measures& m) { for (auto val : m) s << ',' << val; }
struct Equal {
    I total{}, nonempty{}, answered{}, has_output{}, scored{}, native{}, diagnostic{};
    std::array<V,columns.size()> fields;
    void add(const Cell& c, const Measures& m) {
        ++total;
        nonempty += c.full > 0;
        answered += c.answers > 0;
        has_output += c.outputs > 0;
        scored += c.scored > 0;
        native += c.native.n > 0;
        diagnostic += c.diagnostic.n > 0;
        for (std::size_t i=0;i<m.size();++i) keep(fields[i],m[i]);
    }
    Measures compute() const {
        Measures m;
        for (std::size_t i=0;i<m.size();++i) m[i] = mean(fields[i]);
        return m;
    }
    double tail() const {
        auto v = fields[5];
        std::sort(v.begin(),v.end());
        return quantile(v,.95);
    }
};
// One shared sample of 20-consecutive-date blocks across all policies of the
// same window. Do not remove no-score days before drawing blocks.
struct Blocks {
    std::vector<std::vector<int>> starts;
    int n{};
    Blocks(const fs::path& p,int size) : n(size) {
        std::ifstream in(p);
        check(in && n >= 20, "missing bootstrap calendar");
        for (int i=0;i<4999;++i) {
            auto& row=starts.emplace_back();
            for (int j=0;j<n;j+=20) {
                int start{};
                check(in >> start && start >= 0 && start + 20 <= n, "invalid block start");
                row.push_back(start);
            }
        }
        std::string extra;
        check(!(in >> extra), "extra block draws");
    }
    struct CI { I days{}, draws{}; double point, low, high; };
    CI estimate(const V& v) const {
        check(int(v.size()) == n, "misaligned days");
        V sums(n+1), values;
        std::vector<int> count(n+1);
        for (int i=0;i<n;++i) {
            sums[i+1] = sums[i] + (valid(v[i]) ? v[i] : 0.);
            count[i+1] = count[i] + valid(v[i]);
        }
        values.reserve(starts.size());
        for (const auto& row : starts) {
            double sum=0;
            int obs=0, left=n;
            for (auto start : row) {
                const auto end = start + std::min(20,left);
                sum += sums[end] - sums[start];
                obs += count[end] - count[start];
                left -= 20;
            }
            keep(values,ratio(sum,obs));
        }
        std::sort(values.begin(), values.end());
        return {count.back(), I(values.size()), ratio(sums.back(),count.back()),
                quantile(values,.025), quantile(values,.975)};
    }
};
} // namespace navtrial
