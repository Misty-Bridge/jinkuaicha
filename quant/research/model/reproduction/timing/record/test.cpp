#include "record.hpp"
#include <algorithm>
#include <iostream>

using namespace record;
namespace {
void close(R x, R y) { require(std::abs(x-y) < 1e-13L, "numeric disagreement"); }
void reject(auto f) {
    try { f(); } catch (const std::exception&) { return; }
    throw std::runtime_error("accepted invalid history");
}
Row example(double m, int side, int n = 60) {
    Row r;
    r.m = m;
    r.side = side;
    r.q = 1;
    r.n = n;
    r.tail = (m <= 4. ? 2. : 1.) / (n + 2);
    r.eligible = true;
    r.local = 1;
    std::vector<double> x(n, 1.);
    x.front() = 4 * side;
    select(r, x);
    return r;
}
void threshold() {
    reject([] { example(3., 1, 59); });
    reject([] { example(4., 1, 127); });
    for (int n = 60; n <= 126; ++n) {
        for (int sign : {-1, 1}) {
            require(!example(2., sign, n).old, "old boundary");
            auto at = example(4., sign, n);
            require(at.old && !at.strict, "strict boundary");
            auto yes = example(std::nextafter(4., 5.), sign, n);
            require(yes.old && yes.strict, "next representable value");
            reject([&] { select(yes, {}); });
        }
    }
    Row z;
    z.eligible = true;
    z.n = 60;
    z.m = 2.;
    z.q = 0.;
    z.side = 1;
    z.tail = 1./62;
    std::array<double, 60> values{};
    select(z, values);
    require(!z.old && !z.strict, "floor at one");
    z.loaded = false;
    z.q = 2.;
    reject([&] { select(z, values); });
    z.q = 0;
    z.tail = .73;
    reject([&] { select(z, values); });
    z.tail = 1./62;
    values[0] = std::numeric_limits<double>::quiet_NaN();
    reject([&] { select(z, values); });
}
void equal_quota() {
    std::vector<Row> rows;
    for (int i = 0; i < 6; ++i) {
        auto r = example(i < 2 ? 5. : 3., 1);
        r.code = 6 - i;
        rows.push_back(r);
    }
    Slice board;
    for (int i = 0; i < 4; ++i) board.push_back(&rows[i]);
    rank(board, 0);
    for (auto* r : board) require(!r->masks[0].chosen && !r->masks[0].k, "n threshold");
    board.push_back(&rows[4]);
    rows[4].z = 5.;
    rows[4].tail = rows[0].tail;
    rank(board, 0);
    require(rows[4].masks[0].z_top && rows[4].masks[0].tail_top && !rows[0].masks[0].z_top &&
            rows[0].masks[0].chosen, "tie order");
    for (int mask = 0; mask < 243; ++mask) {
        int t = mask;
        for (auto* r : board) { r->loss = (t % 3) - 1; t /= 3; }
        for (int comp = 0; comp <= 1; ++comp) {
            MatchDay d;
            for (auto* r : board) d.add(*r, 0, comp);
            R lo = 100, hi = -100;
            for (int b = 0; b < 32; ++b) {
                int gap = 0;
                for (int i = 0; i < 5; ++i) {
                    auto& r = rows[i];
                    auto m = r.masks[0];
                    int e = r.loss < 0 ? (b >> i) & 1 : r.loss;
                    gap += e * ((comp ? m.tail_top : m.z_top) - m.chosen);
                }
                lo = std::min(lo, 50.L * gap);
                hi = std::max(hi, 50.L * gap);
            }
            auto f = d.fields();
            close(f["lower_pp"], lo);
            close(f["upper_pp"], hi);
        }
    }
}
I nested() {
    I seen = 0;
    for (int k = 0; k <= 5; ++k) {
        for (int mask = 0; mask < 243; ++mask) {
            std::array<Row,5> cells;
            Panel g;
            int t = mask;
            for (int i = 0; i < 5; ++i) {
                auto& r = cells[i];
                r = example(i < k ? 5. : 3., 1);
                r.loss = (t % 3) - 1;
                r.current = 6.;
                t /= 3;
                g.add(r, 2);
            }
            auto f = g.paired();
            if (!k) { require(std::isnan(f["acc_change_lo"]), "no-answer ratio"); continue; }
            R lo = 1, hi = -1;
            for (int b = 0; b < 32; ++b) {
                int old = 0, fresh = 0;
                for (int i = 0; i < 5; ++i) {
                    int e = cells[i].loss < 0 ? (b >> i) & 1 : cells[i].loss;
                    old += e;
                    fresh += i < k ? e : 0;
                }
                R change = old / 5.L - R(fresh) / k;
                lo = std::min(lo, change);
                hi = std::max(hi, change);
                ++seen;
            }
            close(f["acc_change_lo"], lo);
            close(f["acc_change_hi"], hi);
        }
    }
    return seen;
}
void moving() {
    std::vector<R> x(41, ratio(0, 0));
    Starts blocks(repeats, {0, 0, 0});
    x[0] = 1;
    require(evaluate(x, blocks).valid == 0, "one active day");
    x[40] = 3;
    blocks[0] = {21, 21, 21};
    blocks[1] = {1, 1, 1};
    auto s = evaluate(x, blocks);
    require(s.valid == 4998 && s.empty == 1, "empty resamples");
    close(s.avg, 2);
    close(s.lo, 1);
    close(s.hi, 1);
    blocks[0][0] = 22;
    reject([&] { evaluate(x, blocks); });
}
} // namespace
int main() try {
    threshold();
    equal_quota();
    moving();
    auto cases = nested();
    std::cout << "PASS history lengths 60-126, both signs, rank ties, 15552 matched and "
              << cases << " nested assignments, calendar gaps\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
