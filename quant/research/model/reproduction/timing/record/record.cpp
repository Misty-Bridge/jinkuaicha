#include "record.hpp"
#include <algorithm>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace record {
void require(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}
R ratio(R a, I n) {
    return n ? a / n : std::numeric_limits<R>::quiet_NaN();
}
void select(Row& r, std::span<const double> xs) {
    require(r.eligible && !r.loaded, "unexpected or duplicate history");
    require(r.n >= 60 && r.n <= 126 && r.n == int(xs.size()), "missing or invalid history");
    require(r.side >= -1 && r.side <= 1 && std::isfinite(r.m) && r.m >= 0 &&
            std::isfinite(r.q) && r.q >= 0, "invalid score");
    std::array<double, 126> errors{};
    int i = 0, bad = 0;
    for (double x : xs) {
        require(std::isfinite(x), "nonfinite history");
        errors[i++] = std::abs(x);
        bad += r.side > 0 ? x >= r.m : r.side < 0 ? x <= -r.m : x != 0.;
    }
    const int idx = (9 * r.n + 9) / 10 - 1;
    std::sort(errors.begin(), errors.begin() + r.n);
    require(errors[idx] == r.q, "history quantile disagreement");
    require((1. + bad) / (r.n + 2) == r.tail, "one-sided tail disagreement");
    r.maximum = errors[r.n - 1];
    r.z = r.m / std::max(1., r.q);
    r.old = r.z > 2.;
    require(!r.old || r.side != 0, "answered zero sign");
    r.strict = r.old && r.m > r.maximum;
    r.loaded = true;
}
void rank(Slice group, int scope) {
    const int n = int(group.size());
    const int k = n < 5 ? 0 : int(std::count_if(group.begin(), group.end(), [](Row* r){return r->strict;}));
    for (auto* r : group) {
        require(r->loaded && r->eligible && (scope || r->local), "ineligible in equal quota");
        r->masks.at(scope) = Row::Match{n, k, int(n >= 5 && r->strict), 0, 0};
    }
    if (!k) return;
    std::sort(group.begin(), group.end(), [](auto r, auto s) {
        return std::pair(-r->z, r->code) < std::pair(-s->z, s->code);
    });
    for (int i = 0; i < k; ++i) {
        require(group[i]->old, "Z ranking entered below threshold");
        group[i]->masks[scope].z_top = 1;
    }
    std::sort(group.begin(), group.end(), [](auto r, auto s) {
        return std::tie(r->tail, r->code) < std::tie(s->tail, s->code);
    });
    for (int i = 0; i < k; ++i) group[i]->masks[scope].tail_top = 1;
}
void Counts::add(const Row& r) {
    ++n;
    errors += r.loss == 1;
    miss += r.loss < 0;
}
void Counts::append(Fields& f, const std::string& p) const {
    f[p + "n"] = n;
    f[p + "known"] = known();
    f[p + "wrong"] = errors;
    f[p + "correct"] = known() - errors;
    f[p + "missing"] = miss;
    f[p + "acc_known"] = ratio(known() - errors, known());
    f[p + "acc_lo"] = ratio(known() - errors, n);
    f[p + "acc_hi"] = ratio(n - errors, n);
}
void Panel::add(const Row& r, int side) {
    ++total;
    insufficient += r.n < 60;
    if (!r.eligible || (side != 2 && r.side != side)) return;
    require(r.loaded && (!r.strict || r.old), "invalid nested choice");
    ++good;
    n60 += r.n == 60;
    n126 += r.n == 126;
    sum_exch += 1.L / (r.n + 1);
    ties_max += r.old && r.m == r.maximum;
    ties_z += r.z == 2;
    at_cap += r.maximum >= 2 * std::max(r.q, 1.);
    if (r.loss >= 0) {
        require(std::isfinite(r.current) && r.current >= 0, "missing numeric residual");
        records += r.current > r.maximum;
        records_and_wrong += r.current > r.maximum && r.loss == 1;
        violations += r.strict && r.loss == 1 && r.current <= r.maximum;
    }
    if (r.old) picked[0].add(r);
    if (r.strict) picked[1].add(r);
    if (r.old && !r.strict) dropped.add(r);
}
Fields Panel::paired() const {
    auto& a = picked[0];
    auto& b = picked[1];
    require(a.n == b.n + dropped.n && a.errors == b.errors + dropped.errors &&
            a.miss == b.miss + dropped.miss, "nested contrast");
    Fields f{{"total", total}, {"eligible", good}, {"n_below60_all", insufficient},
             {"n_60", n60}, {"n_126", n126}, {"mean_inverse_nplus1", ratio(sum_exch, good)},
             {"max_at_least_z_cut", at_cap}, {"max_equal_among_z", ties_max},
             {"z_equal", ties_z}, {"new_records_known", records},
             {"new_records_wrong", records_and_wrong}, {"inclusion_failures", violations},
             {"coverage_change", ratio(-dropped.n, good)},
             {"all_coverage_change", ratio(-dropped.n, total)},
             {"acc_change_known", ratio(a.errors, a.known()) - ratio(b.errors, b.known())}};
    a.append(f, "z_");
    b.append(f, "strict_");
    dropped.append(f, "removed_");
    // One shared label contributes once. Retained errors have negative
    // coefficient 1/K - 1/k, removed errors positive coefficient 1/K.
    f["acc_change_lo"] = ratio(a.errors + b.miss, a.n) - ratio(b.errors + b.miss, b.n);
    f["acc_change_hi"] = ratio(a.errors + dropped.miss, a.n) - ratio(b.errors, b.n);
    if (b.n) require(f["acc_change_lo"] <= f["acc_change_hi"] + 1e-15L, "nested endpoints");
    return f;
}
void MatchDay::add(const Row& r, int scope, int comparison) {
    if (!r.eligible) return;
    ++good;
    auto& m = r.masks[scope];
    allowed += m.n >= 5;
    bool a = comparison == 0 ? m.z_top : m.tail_top;
    bool b = m.chosen;
    if (a) base.add(r);
    if (b) trial.add(r);
    if (a && b) both.add(r);
    if (a && !b) removed.add(r);
    if (!a && b) added.add(r);
}
Fields MatchDay::fields() const {
    const I k = trial.n;
    require(k == base.n && k == both.n + added.n && removed.n == added.n, "matched quotas");
    const auto diff = removed.errors - added.errors;
    require(diff == base.errors - trial.errors && both.miss + added.miss == trial.miss &&
            both.miss + removed.miss == base.miss, "shared label");
    Fields f{{"eligible", good}, {"eligible_with_5", allowed}, {"k", k}, {"both", both.n},
             {"both_missing", both.miss}, {"swap_each", added.n},
             {"base_only_wrong", removed.errors}, {"base_only_missing", removed.miss},
             {"strict_only_wrong", added.errors}, {"strict_only_missing", added.miss},
             {"base_wrong", base.errors}, {"base_known", base.known()},
             {"strict_wrong", trial.errors}, {"strict_known", trial.known()},
             {"known_pp", ratio(100 * diff, k)},
             {"lower_pp", ratio(100 * (diff - added.miss), k)},
             {"upper_pp", ratio(100 * (diff + removed.miss), k)},
             {"scored_pp", ratio(100 * base.errors, base.known()) - ratio(100 * trial.errors, trial.known())}};
    f["complete_pp"] = ratio(100 * diff, (base.miss || trial.miss) ? 0 : k);
    f["identified_pp"] = ratio(100 * diff, (added.miss || removed.miss) ? 0 : k);
    return f;
}
namespace {
R percentile(const std::vector<R>& ordered, R p) {
    if (ordered.empty()) return ratio(0, 0);
    const R h = (ordered.size() - 1) * p;
    auto i = std::size_t(h);
    return ordered[i] + (h - i) * (ordered[std::min(i + 1, ordered.size() - 1)] - ordered[i]);
}
}
Sample evaluate(std::span<const R> x, const Starts& blocks) {
    Sample s;
    const int days = int(x.size());
    std::vector<R> sums(days + 1);
    std::vector<int> seen(days + 1);
    for (int i = 0; i < days; ++i) {
        sums[i + 1] = sums[i] + (std::isfinite(x[i]) ? x[i] : 0.L);
        seen[i + 1] = seen[i] + std::isfinite(x[i]);
    }
    s.n = seen.back();
    s.avg = ratio(sums.back(), s.n);
    s.lo = s.hi = ratio(0, 0);
    if (s.n < 2 || days < length * 2) return s;
    require(blocks.size() == repeats, "wrong replicate count");
    std::vector<R> means;
    for (auto& starts : blocks) {
        require(int(starts.size()) == (days + length - 1) / length, "wrong blocks per replicate");
        R num = 0;
        int den = 0, left = days;
        for (int start : starts) {
            require(start >= 0 && start <= days - length, "invalid block start");
            int stop = start + std::min(left, length);
            num += sums[stop] - sums[start];
            den += seen[stop] - seen[start];
            left -= stop - start;
        }
        if (den) means.push_back(num / den);
        else ++s.empty;
    }
    s.valid = int(means.size());
    std::sort(means.begin(), means.end());
    s.lo = percentile(means, .025L);
    s.hi = percentile(means, .975L);
    return s;
}
} // namespace record
