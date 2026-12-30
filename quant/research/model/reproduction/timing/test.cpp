#include "timing.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <limits>

using namespace timing;
namespace {
constexpr unsigned n = 6, limit = 1 << n;
constexpr unsigned fund[] = {0b001111, 0b110000};
constexpr unsigned month[] = {0b000111, 0b001000, 0b110000};
using Values = std::array<Real, 15>;
using Oracle = std::array<Values, limit>;
int pop(unsigned v) { return std::popcount(v); }
Real exact(unsigned x, unsigned y) { return Real(pop(x & y)); }
void equal(Real a, Real b) { require(std::abs(a - b) < 1e-12L, "oracle mismatch"); }
double score(const Row& r, int j) { return j == 0 ? r.s0 : j == 1 ? -r.q : -r.tail; }

// Enumerate *all* subsets complying with all quotas. Validate the ranking
// by every pair across the cut. Does not sort or use the production formulas.
Oracle oracle(Rows rows, unsigned actual, std::span<const unsigned> groups) {
    std::vector<unsigned> random;
    std::array<std::vector<unsigned>, 3> ties;
    std::array<unsigned, 3> primary{};
    std::array<int, 3> hits{};
    for (unsigned set = 0; set < limit; ++set) {
        bool equal_quota = true;
        for (auto g : groups) equal_quota &= pop(set & g) == pop(actual & g);
        if (!equal_quota) continue;
        random.push_back(set);
        for (int j = 0; j < 3; ++j) {
            bool valid = true, lex = true;
            for (auto g : groups) {
                for (unsigned x = 0; x < n; ++x) {
                    if (!(g & set & (1u << x))) continue;
                    for (unsigned y = 0; y < n; ++y) {
                        if (!(g & ~set & (1u << y))) continue;
                        auto s = score(*rows[x], j), t = score(*rows[y], j);
                        if (s < t) valid = false;
                        if (s == t && rows[x]->date > rows[y]->date) lex = false;
                    }
                }
            }
            if (valid) {
                ties[j].push_back(set);
                if (lex) { primary[j] = set; ++hits[j]; }
            }
        }
    }
    for (auto h : hits) require(h == 1, "nonunique chronological tie-break");
    Oracle all{};
    for (unsigned e = 0; e < limit; ++e) {
        auto& v = all[e];
        Real expected = 0;
        for (auto set : random) expected += exact(set, e) / random.size();
        v[0] = expected;
        v[1] = expected - exact(actual, e);
        v[2] = Real(pop(actual)) * pop(e) / n - expected;
        for (int j = 0; j < 3; ++j) {
            const int i = 3 + j * 4;
            v[i] = exact(primary[j], e) - exact(actual, e);
            v[i + 1] = n;
            v[i + 2] = -Real(n);
            for (unsigned set : ties[j]) {
                Real gain = exact(set, e) - exact(actual, e);
                v[i + 1] = std::min(v[i + 1], gain);
                v[i + 2] = std::max(v[i + 2], gain);
                v[i + 3] += gain / ties[j].size();
            }
        }
    }
    return all;
}
void compare(const Aggregate& a, const Values& lo, const Values& hi) {
    equal(a.random.lo, lo[0]); equal(a.random.hi, hi[0]);
    equal(a.when.lo, lo[1]); equal(a.when.hi, hi[1]);
    equal(a.composition.lo, lo[2]); equal(a.composition.hi, hi[2]);
    for (int j = 0; j < 3; ++j) {
        const int i = 3 + j * 4;
        auto& c = a.controls[j];
        equal(c.wrong_only_c - c.wrong_only_a - c.missing_only_a, lo[i]);
        equal(c.wrong_only_c - c.wrong_only_a + c.missing_only_c, hi[i]);
        equal(c.any_order.lo, lo[i + 1]); equal(c.any_order.hi, hi[i + 2]);
        equal(c.lottery.lo, lo[i + 3]); equal(c.lottery.hi, hi[i + 3]);
    }
}
template<class F> void reject(F fn) {
    try { fn(); } catch (const std::exception&) { return; }
    throw std::runtime_error("invalid input accepted");
}
} // namespace

int main() try {
    require(!answers(2., 0.) && !answers(2., 1.) && !answers(4., 2.) &&
            answers(std::nextafter(2., 3.), 0.), "threshold boundary");
    reject([] { answers(-1., 0.); });
    reject([] { answers(2., std::numeric_limits<double>::infinity()); });
    const auto empty = analyze({});
    require(std::isnan(empty.fund.fields({}).at("timing_lo")), "empty rate");
    Row row{20240101, 1, 1, 1, 2., 1., 1., .5, 0, 1};
    const Row* dup[]{&row, &row};
    reject([&] { analyze(dup); });
    row.actual = 1;
    reject([&] { analyze(Rows(dup, 1)); });
    std::array<Row, n> entries;
    std::vector<const Row*> rows;
    for (const auto& r : entries) rows.push_back(&r);
    constexpr int dates[]{20240101, 20240102, 20240103, 20240201, 20240101, 20240102};
    constexpr double q[]{1., 1.5, 1.5, 2., 2., 2.};
    Count cases = 0, exhaustive = 0;
    for (unsigned chosen = 0; chosen < limit; ++chosen) {
        for (unsigned i = 0; i < n; ++i) {
            const auto a = int((chosen >> i) & 1);
            double m = 2 * q[i] + .5 * a;
            entries[i] = Row{dates[i], i < 4 ? 1 : 2, 1, 1, m, q[i], m - q[i], i == 2 ? .1 : .2, a, 0};
        }
        const auto f = oracle(rows, chosen, fund);
        const auto m = oracle(rows, chosen, month);
        for (unsigned mask = 0; mask < 729; ++mask) {
            unsigned state = mask, bad = 0, missing = 0;
            for (unsigned i = 0; i < n; ++i) {
                auto e = int(state % 3) - 1;
                entries[i].loss = e;
                if (e == 1) bad |= 1u << i;
                if (e < 0) missing |= 1u << i;
                state /= 3;
            }
            const auto x = analyze(rows);
            Values fl, fh, ml, mh;
            fl.fill(n); ml.fill(n); fh.fill(-Real(n)); mh.fill(-Real(n));
            Real bridge_lo = n, bridge_hi = -Real(n);
            for (unsigned e = 0; e < limit; ++e) {
                if ((e & ~missing) != bad) continue;
                ++exhaustive;
                auto b = f[e][0] - m[e][0];
                bridge_lo = std::min(bridge_lo, b);
                bridge_hi = std::max(bridge_hi, b);
                for (unsigned t = 0; t < fl.size(); ++t) {
                    fl[t] = std::min(fl[t], f[e][t]);
                    fh[t] = std::max(fh[t], f[e][t]);
                    ml[t] = std::min(ml[t], m[e][t]);
                    mh[t] = std::max(mh[t], m[e][t]);
                }
            }
            compare(x.fund, fl, fh);
            compare(x.fund_month, ml, mh);
            equal(x.fund_month.across_month.lo, bridge_lo);
            equal(x.fund_month.across_month.hi, bridge_hi);
            ++cases;
        }
    }
    std::cout << "PASS " << cases << " labelled panels " << exhaustive << " completions\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
