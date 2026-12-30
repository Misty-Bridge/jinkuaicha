#include "timing.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace timing {
void require(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}
bool answers(double m, double q) {
    require(std::isfinite(m) && m >= 0 && std::isfinite(q) && q >= 0, "invalid margin or scale");
    return m / std::max(q, 1.) > 2.;
}
void Counts::add(const Row& r) {
    ++n;
    k += r.actual;
    wrong += r.loss == 1;
    missing += r.loss == -1;
    wrong_a += r.actual && r.loss == 1;
    missing_a += r.actual && r.loss == -1;
}
void Interval::add(Real lower, Real upper) {
    require(lower <= upper + 1e-12L, "reversed interval");
    lo += lower;
    hi += upper;
}

namespace {
Real divide(Real a, Count n) {
    return n ? a / n : std::numeric_limits<Real>::quiet_NaN();
}
void scaled(Fields& f, const std::string& key, Interval x, Count denom) {
    f[key + "_lo"] = divide(x.lo, denom);
    f[key + "_hi"] = divide(x.hi, denom);
}
Counts count(Rows rows) {
    Counts result;
    for (auto r : rows) result.add(*r);
    return result;
}
void linear(Interval& dest, Real coefficient, const Counts& v) {
    const auto known = coefficient * v.wrong;
    const auto all = coefficient * (v.wrong + v.missing);
    dest.add(std::min(known, all), std::max(known, all));
}
// Conditional on the quota, missing selected labels set to 1 minimize the
// alternative-minus-actual gap for every ordering simultaneously. Reverse to maximize.
void rank_group(Control& c, Rows group, const Counts& g, int score) {
    if (g.k == 0) return;
    if (g.n == g.k) {
        c.overlap += g.n;
        c.missing_overlap += g.missing;
        c.wrong_overlap += g.wrong;
        return;
    }
    auto value = [score](const Row* r) {
        return score == 0 ? -r->s0 : score == 1 ? r->q : r->tail;
    };
    std::vector<const Row*> order(group.begin(), group.end());
    std::sort(order.begin(), order.end(), [&](auto a, auto b) {
        return std::pair(value(a), a->date) < std::pair(value(b), b->date);
    });
    const double cut = value(order[g.k - 1]);
    Count above = 0, tied = 0, only_c = 0, only_a = 0;
    Count must_min = 0, must_max = 0, tied_min = 0, tied_max = 0;
    for (Count idx = 0; idx < g.n; ++idx) {
        const auto* r = order[idx];
        const bool chosen = idx < g.k, absent = r->loss < 0, bad = r->loss == 1;
        if (chosen && r->actual) {
            ++c.overlap;
            c.missing_overlap += absent;
            c.wrong_overlap += bad;
        } else if (chosen) {
            ++only_c;
            c.missing_only_c += absent;
            c.wrong_only_c += bad;
        } else if (r->actual) {
            ++only_a;
            c.missing_only_a += absent;
            c.wrong_only_a += bad;
        }
        const Count low = bad || (absent && r->actual);
        const Count high = bad || (absent && !r->actual);
        if (value(r) < cut) {
            ++above;
            must_min += low;
            must_max += high;
        } else if (value(r) == cut) {
            ++tied;
            tied_min += low;
            tied_max += high;
        }
    }
    require(only_a == only_c && above < g.k && g.k <= above + tied, "invalid top-k partition");
    c.swapped += only_c;
    c.switched_groups += only_c > 0;
    const Count take = g.k - above;
    if (take < tied) {
        ++c.at_cut;
        c.tied += tied;
        c.picked_tied += take;
    }
    const auto base_lo = must_min - g.wrong_a - g.missing_a;
    const auto base_hi = must_max - g.wrong_a;
    c.any_order.add(base_lo + std::max<Count>(0, take - (tied - tied_min)),
                    base_hi + std::min(take, tied_max));
    c.lottery.add(base_lo + Real(take) * tied_min / tied,
                  base_hi + Real(take) * tied_max / tied);
}

void add_group(Aggregate& a, Rows group, const Counts& fund, const Counts& pool) {
    const Counts g = count(group);
    const Real p = Real(g.k) / g.n;
    ++a.groups;
    a.zero += g.k == 0;
    a.full += g.k == g.n;
    if (g.k && g.k < g.n) {
        a.mixed_rows += g.n;
        a.mixed_answers += g.k;
    }
    for (auto item : group) a.total.add(*item);
    a.random.add(p * g.wrong, p * (g.wrong + g.missing));
    const Real when0 = p * g.wrong - g.wrong_a;
    a.when.add(when0 - (1 - p) * g.missing_a, when0 + p * (g.missing - g.missing_a));
    a.when_at_zero += when0;
    a.when_at_one += p * (g.wrong + g.missing) - g.wrong_a - g.missing_a;
    // All coefficients are in equivalent numbers of errors. Integer cross
    // products give exact signs, even if the shares agree.
    const auto mix = Real(pool.k * g.n - pool.n * g.k) / (pool.n * g.n);
    const auto bridge = Real(fund.k * g.n - fund.n * g.k) / (fund.n * g.n);
    linear(a.composition, mix, g);
    linear(a.across_month, bridge, g);
    a.compose_at_lower += mix * (g.wrong + g.missing_a);
    a.compose_at_upper += mix * (g.wrong + g.missing - g.missing_a);
    a.compose_at_zero += mix * g.wrong;
    a.compose_at_one += mix * (g.wrong + g.missing);
    a.across_at_lower += bridge * (g.wrong + g.missing_a);
    a.across_at_upper += bridge * (g.wrong + g.missing - g.missing_a);
    for (int i = 0; i < 3; ++i) rank_group(a.controls[i], group, g, i);
}
void close(Real a, Real b) {
    require(std::abs(a - b) <= 1e-9L, "decomposition does not close");
}
void check(Aggregate const& a, Counts const& pool) {
    const auto& g = a.total;
    require(g.n == pool.n && g.k == pool.k && g.wrong == pool.wrong && g.missing == pool.missing &&
            g.wrong_a == pool.wrong_a && g.missing_a == pool.missing_a, "group partition mismatch");
    if (!g.k) return;
    const Real p = Real(g.k) / g.n;
    close(a.compose_at_lower + a.when.lo, p * (g.wrong + g.missing_a) - g.wrong_a - g.missing_a);
    close(a.compose_at_upper + a.when.hi, p * (g.wrong + g.missing - g.missing_a) - g.wrong_a);
    close(a.compose_at_zero + a.when_at_zero, p * g.wrong - g.wrong_a);
    close(a.compose_at_one + a.when_at_one, p * (g.wrong + g.missing) - g.wrong_a - g.missing_a);
    for (const auto& c : a.controls) {
        require(c.overlap + c.swapped == g.k, "control changed quota");
        require(c.wrong_overlap + c.wrong_only_a == g.wrong_a &&
                c.missing_overlap + c.missing_only_a == g.missing_a, "shared labels counted twice");
        require(c.any_order.lo <= c.lottery.lo + 1e-9L && c.lottery.hi <= c.any_order.hi + 1e-9L &&
                c.any_order.lo <= c.wrong_only_c - c.wrong_only_a - c.missing_only_a &&
                c.wrong_only_c + c.missing_only_c - c.wrong_only_a <= c.any_order.hi, "tie range");
    }
}
} // namespace

Fields Control::fields(const Counts& d) const {
    Fields out{{"common", overlap}, {"common_missing", missing_overlap}, {"common_errors", wrong_overlap},
               {"swap_each", swapped}, {"switched_groups", switched_groups},
               {"z_only_missing", missing_only_a}, {"other_only_missing", missing_only_c},
               {"z_only_errors", wrong_only_a}, {"other_only_errors", wrong_only_c},
               {"tie_groups", at_cut}, {"tie_candidates", tied}, {"tie_picks", picked_tied}};
    auto err = wrong_overlap + wrong_only_c;
    auto m = missing_overlap + missing_only_c;
    scaled(out, "other_risk", {Real(err), Real(err + m)}, d.k);
    auto difference = Real(wrong_only_c - wrong_only_a);
    scaled(out, "gain", {difference - missing_only_a, difference + missing_only_c}, d.k);
    scaled(out, "gain_tie_range", any_order, d.k);
    scaled(out, "gain_tie_mean", lottery, d.k);
    return out;
}

Fields Aggregate::fields(const Counts& d) const {
    const auto& g = total;
    Fields out{{"n", g.n}, {"k", g.k}, {"groups", groups}, {"all_reject", zero}, {"all_answer", full},
               {"mixed", groups - full - zero}, {"mixed_rows", mixed_rows}, {"mixed_answers", mixed_answers},
               {"errors", g.wrong}, {"missing", g.missing}, {"answer_errors", g.wrong_a},
               {"answer_missing", g.missing_a}, {"coverage", divide(g.k, g.n)},
               {"random_errors_lo", random.lo}, {"random_errors_hi", random.hi},
               {"avoided_count_lo", when.lo}, {"avoided_count_hi", when.hi},
               {"risk_known", divide(g.wrong, g.n - g.missing)},
               {"answer_risk_known", divide(g.wrong_a, g.k - g.missing_a)}};
    scaled(out, "risk", {Real(g.wrong), Real(g.wrong + g.missing)}, g.n);
    scaled(out, "answer_risk", {Real(g.wrong_a), Real(g.wrong_a + g.missing_a)}, g.k);
    scaled(out, "random_risk", random, g.k);
    // Decomposition columns in a stratum table are contributions to the pooled rate.
    scaled(out, "composition", composition, d.k);
    scaled(out, "timing", when, d.k);
    scaled(out, "across_month", across_month, d.k);
    out["composition_at_total_lo"] = divide(compose_at_lower, d.k);
    out["composition_at_total_hi"] = divide(compose_at_upper, d.k);
    out["across_at_total_lo"] = divide(across_at_lower, d.k);
    out["across_at_total_hi"] = divide(across_at_upper, d.k);
    out["total_lo"] = divide(g.wrong + g.missing_a, d.n) - divide(g.wrong_a + g.missing_a, d.k);
    out["total_hi"] = divide(g.wrong + g.missing - g.missing_a, d.n) - divide(g.wrong_a, d.k);
    return out;
}

Result analyze(Rows rows, const Callback& emit_group) {
    Result result;
    require(rows.size() <= 10000000, "integer product limit");
    std::pair<int, int> previous{-1, -1};
    for (auto r : rows) {
        require(r && previous < std::pair(r->code, r->date), "unordered or duplicate row");
        previous = {r->code, r->date};
        require(r->actual == int(answers(r->m, r->q)) && r->loss >= -1 && r->loss <= 1,
                "invalid answer or label");
        require(std::isfinite(r->s0) && std::abs(r->s0 - (r->m - r->q)) < 1e-9 &&
                std::isfinite(r->tail) && r->tail > 0 && r->tail < 1, "invalid comparator");
    }
    const auto pool = count(rows);
    auto process = [&](Aggregate& agg, Rows group, int month, const Counts& fund) {
        add_group(agg, group, fund, pool);
        if (emit_group) {
            Aggregate item;
            add_group(item, group, fund, pool);
            emit_group(group.front()->code, month, item, pool);
        }
    };
    while (!rows.empty()) {
        std::size_t i = 1;
        while (i < rows.size() && rows[i]->code == rows.front()->code) ++i;
        auto current = rows.first(i);
        const Counts fund = count(current);
        process(result.fund, current, 0, fund);
        while (!current.empty()) {
            const int month = current.front()->date / 100;
            std::size_t j = 1;
            while (j < current.size() && current[j]->date / 100 == month) ++j;
            process(result.fund_month, current.first(j), month, fund);
            current = current.subspan(j);
        }
        rows = rows.subspan(i);
    }
    const auto& f = result.fund;
    const auto& m = result.fund_month;
    check(f, pool);
    check(m, pool);
    close(f.when.lo - m.when.lo, m.across_at_lower);
    close(f.when.hi - m.when.hi, m.across_at_upper);
    close(m.compose_at_lower - f.compose_at_lower, m.across_at_lower);
    close(m.compose_at_upper - f.compose_at_upper, m.across_at_upper);
    return result;
}
} // namespace timing
