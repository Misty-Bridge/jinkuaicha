#include "exchange.hpp"
#include <algorithm>
#include <bit>
#include <chrono>
#include <limits>
#include <stdexcept>

namespace exchange {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
namespace {
using Mask = std::uint32_t;
struct Fund {
    Mask eligible{}, answered{};
    std::array<Cell*, 31> slots{};
};
Real rate(Real num, I denom) {
    return denom ? num / denom : std::numeric_limits<Real>::quiet_NaN();
}
void add_days(Mask days, const Fund& left, const Fund& right, I count, int scope) {
    while (days) {
        auto i = std::countr_zero(days);
        left.slots[i]->h[scope] += count;
        right.slots[i]->h[scope] += count;
        days &= days - 1;
    }
}
} // namespace

I compute(std::span<Cell> cells, int scope) {
    check(scope == 0 || scope == 1, "unknown scope");
    check(cells.size() <= 10000000, "input too large");
    std::map<std::pair<int, int>, std::map<int, Fund>> groups;
    std::map<int, std::pair<int,int>> roster;
    for (auto& c : cells) {
        check((c.board == 0 || c.board == 1) && (c.local == 0 || c.local == 1) &&
              (c.a == 0 || c.a == 1) && c.code >= 0 && c.code <= 999999, "cell flags");
        const auto label = std::pair(c.board, c.local);
        check(roster.try_emplace(c.code, label).first->second == label, "roster drift");
        const auto date = std::chrono::year(c.date / 10000) / (c.date / 100 % 100) / (c.date % 100);
        check(c.date >= 19000101 && c.date < 21000101 && date.ok(), "calendar");
        c.h[scope] = 0;
        if (!scope && !c.local) continue;
        auto& f = groups[{c.date / 100, c.board}][c.code];
        const int slot = c.date % 100 - 1;
        const auto bit = Mask{1} << slot;
        check((f.eligible & bit) == 0, "duplicate fund-date key");
        f.eligible |= bit;
        if (c.a) f.answered |= bit;
        f.slots[slot] = &c;
    }
    I total = 0;
    for (auto& [key, group] : groups) {
        I next = 0;
        // Fund pairs are visited once, in code order. The two directed day
        // sets are disjoint. A Cartesian product contains each rectangle once.
        for (auto i = group.begin(); i != group.end(); ++i) {
            const auto& left = i->second;
            for (auto j = std::next(i); j != group.end(); ++j) {
                const auto& right = j->second;
                const Mask u = left.answered & right.eligible & ~right.answered;
                const Mask v = right.answered & left.eligible & ~left.answered;
                if (!u || !v) continue;
                const I nu = std::popcount(u), nv = std::popcount(v);
                next += nu * nv;
                add_days(u, left, right, nv, scope);
                add_days(v, left, right, nu, scope);
            }
        }
        std::array<I, 31> dates{};
        I absolute = 0;
        for (auto& [code, f] : group) {
            I balance = 0;
            for (int day = 0; day < 31; ++day) {
                const auto* c = f.slots[day];
                if (!c) continue;
                const I signed_h = (1 - 2 * c->a) * c->h[scope];
                balance += signed_h;
                dates[day] += signed_h;
                absolute += c->h[scope];
            }
            check(balance == 0, "nonzero fund-month weight");
        }
        for (I d : dates) check(d == 0, "nonzero board-day weight");
        check(absolute == 4 * next, "lost cell multiplicity");
        total += next;
    }
    return total;
}

void Summary::add(const Cell& r, I h) {
    check(h >= 0 && r.loss >= -1 && r.loss <= 1, "invalid loss or weight");
    auto& g = by_answer.at(r.a);
    ++g.n;
    g.missing += r.loss < 0;
    g.errors += r.loss == 1;
    all_funds.insert(r.code);
    all_days.insert(r.date);
    if (h == 0) return;
    ++g.covered;
    g.unknown_covered += r.loss < 0;
    g.weight += h;
    if (r.loss < 0) g.missing_weight += h;
    if (r.loss == 1) g.bad_weight += h;
    largest = std::max(h, largest);
    funds.insert(r.code);
    days.insert(r.date);
    board_days.insert(r.date * 2 + r.board);
}
void Summary::merge(const Summary& s) {
    for (int j = 0; j < 2; ++j) {
        auto& a = by_answer[j];
        const auto& b = s.by_answer[j];
        a.n += b.n;
        a.missing += b.missing;
        a.errors += b.errors;
        a.covered += b.covered;
        a.unknown_covered += b.unknown_covered;
        a.weight += b.weight;
        a.bad_weight += b.bad_weight;
        a.missing_weight += b.missing_weight;
    }
    largest = std::max(largest, s.largest);
    all_funds.insert(s.all_funds.begin(), s.all_funds.end());
    all_days.insert(s.all_days.begin(), s.all_days.end());
    funds.insert(s.funds.begin(), s.funds.end());
    days.insert(s.days.begin(), s.days.end());
    board_days.insert(s.board_days.begin(), s.board_days.end());
}
I Summary::rectangles() const {
    check(by_answer[0].weight == by_answer[1].weight && by_answer[0].weight % 2 == 0,
          "invalid participation totals");
    return by_answer[0].weight / 2;
}
I Summary::low() const {
    return by_answer[0].bad_weight - by_answer[1].bad_weight - by_answer[1].missing_weight;
}
I Summary::high() const {
    return by_answer[0].bad_weight - by_answer[1].bad_weight + by_answer[0].missing_weight;
}
BoardMonths months(std::span<const Cell> cells, int scope, int from_year, int to_year) {
    BoardMonths result;
    for (int year = from_year; year <= to_year; ++year)
        for (int m = 1; m <= 12; ++m) result.try_emplace(year * 100 + m);
    for (auto& r : cells) {
        if (!scope && !r.local) continue;
        result.at(r.date / 100).at(r.board).add(r, r.h.at(scope));
    }
    for (auto& [m, s] : result) {
        s[2].merge(s[0]);
        s[2].merge(s[1]);
        check(s[2].rectangles() == s[0].rectangles() + s[1].rectangles(), "board mismatch");
    }
    return result;
}
void Frame::include(const Summary& s) {
    whole.merge(s);
    ++months;
    eligible += !s.all_days.empty();
    if (!s.rectangles()) return;
    ++active;
    positive += s.low() > 0;
    negative += s.high() < 0;
    uncertain += s.low() <= 0 && s.high() >= 0;
    equal_lo += rate(s.low(), s.rectangles() * 2);
    equal_hi += rate(s.high(), s.rectangles() * 2);
}
std::map<std::string, Real> Frame::fields() const {
    const auto& a = whole.by_answer[1];
    const auto& r = whole.by_answer[0];
    const auto j = whole.rectangles();
    const auto d = 2 * j;
    check(positive + negative + uncertain == active && active <= eligible && eligible <= months, "month tally");
    check(whole.low() <= whole.high() && whole.low() >= -d && whole.high() <= d &&
          whole.largest <= j, "local bounds");
    return {
        {"months", months}, {"eligible_months", eligible}, {"rect_months", active},
        {"positive_months", positive}, {"negative_months", negative}, {"zero_possible_months", uncertain},
        {"funds", whole.all_funds.size()}, {"dates", whole.all_days.size()},
        {"rect_funds", whole.funds.size()}, {"rect_dates", whole.days.size()},
        {"rect_board_dates", whole.board_days.size()},
        {"n", a.n + r.n}, {"k", a.n}, {"missing", a.missing + r.missing},
        {"answer_errors", a.errors}, {"answer_missing", a.missing},
        {"coverage", rate(a.n, a.n + r.n)}, {"accuracy_known", 1 - rate(a.errors, a.n - a.missing)},
        {"accuracy_lo", 1 - rate(a.errors + a.missing, a.n)}, {"accuracy_hi", 1 - rate(a.errors, a.n)},
        {"rect_answer", a.covered}, {"rect_reject", r.covered},
        {"rect_answer_missing", a.unknown_covered}, {"rect_reject_missing", r.unknown_covered},
        {"outside_answer", a.n - a.covered}, {"outside_share", rate(a.n - a.covered, a.n)},
        {"rectangles", j}, {"den", d}, {"max_h", whole.largest},
        {"max_cell_weight", rate(whole.largest, d)}, {"max_rectangle_share", rate(whole.largest, j)},
        {"weight_answer_errors", a.bad_weight}, {"weight_reject_errors", r.bad_weight},
        {"weight_answer_missing", a.missing_weight}, {"weight_reject_missing", r.missing_weight},
        {"weighted_actual_lo", rate(a.bad_weight, d)}, {"weighted_actual_hi", rate(a.bad_weight + a.missing_weight, d)},
        {"weighted_swapped_lo", rate(r.bad_weight, d)}, {"weighted_swapped_hi", rate(r.bad_weight + r.missing_weight, d)},
        {"num_lo", whole.low()}, {"num_hi", whole.high()},
        {"d_lo", rate(whole.low(), d)}, {"d_hi", rate(whole.high(), d)},
        {"month_mean_lo", rate(equal_lo, active)}, {"month_mean_hi", rate(equal_hi, active)},
    };
}
} // namespace exchange
