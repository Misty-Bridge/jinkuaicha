#include "exchange.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>

using namespace exchange;
namespace {
using Rectangle = std::array<int, 4>;
void expect_throw(auto fn) {
    try { fn(); } catch (const std::exception&) { return; }
    throw std::runtime_error("invalid case accepted");
}
I trials{}, rectangular{}, completions{};

void brute(int funds, int width, int states) {
    int designs = 1;
    for (int i = 0; i < funds * width; ++i) designs *= states;
    for (int mask = 0; mask < designs; ++mask) {
        int t = mask;
        std::vector<Cell> cells;
        int at[3][3]{};
        for (int i = 0; i < funds; ++i) {
            for (int d = 0; d < width; ++d) {
                const int x = t % states;
                t /= states;
                at[i][d] = x == 0 ? -1 : int(cells.size());
                if (x) cells.push_back({20240101 + 15 * d, i, 0, 1, (x - 1) % 2, (x - 1) / 2 - 1});
            }
        }
        std::vector<Rectangle> rects;
        std::vector<I> expected(cells.size());
        for (int i = 0; i < funds; ++i) for (int j = i + 1; j < funds; ++j) {
            for (int p = 0; p < width; ++p) for (int q = p + 1; q < width; ++q) {
                const Rectangle grid{at[i][p], at[i][q], at[j][p], at[j][q]};
                if (std::find(grid.begin(), grid.end(), -1) != grid.end()) continue;
                auto [a, b, c, d] = grid;
                if (cells[a].a == cells[d].a && cells[b].a == cells[c].a && cells[a].a != cells[b].a) {
                    rects.push_back(grid);
                    for (auto k : grid) ++expected[k];
                }
            }
        }
        ++trials;
        rectangular += !rects.empty();
        check(compute(cells, 0) == I(rects.size()), "wrong rectangle count");
        Summary s;
        int h = 0;
        for (unsigned i = 0; i < cells.size(); ++i) {
            check(cells[i].h[0] == expected[i], "incorrect h");
            s.add(cells[i], expected[i]);
            h += cells[i].loss < 0;
        }
        check(s.rectangles() == I(rects.size()), "wrong denominator");
        if (states == 3) continue;
        I minimum = 10000, maximum = -10000;
        for (int y = 0; y < (1 << h); ++y) {
            ++completions;
            int b = 0;
            int loss[6]{};
            for (unsigned i = 0; i < cells.size(); ++i)
                loss[i] = cells[i].loss < 0 ? (y >> b++) & 1 : cells[i].loss;
            I change = 0;
            for (auto& indices : rects)
                for (int k : indices) change += cells[k].a ? -loss[k] : loss[k];
            minimum = std::min(change, minimum);
            maximum = std::max(change, maximum);
        }
        check(s.low() == minimum && s.high() == maximum, "label bounds not sharp");
    }
}

void separation() {
    std::vector<Cell> x{
        {20240101, 1, 0, 1, 0, 1}, {20240131, 1, 0, 1, 1, 0},
        {20240101, 2, 0, 0, 1, 0}, {20240131, 2, 0, 0, 0, 1},
        {20240101, 3, 1, 1, 1, 0}, {20240131, 3, 1, 1, 0, 1},
        {20240201, 1, 0, 1, 0, 1}, {20240201, 2, 0, 0, 1, 0}
    };
    check(compute(x, 0) == 0, "nonlocal included");
    check(compute(x, 1) == 1, "cross-month or cross-board rectangle");
    auto by_month = months(x, 1, 2024, 2024);
    check(by_month.size() == 12 && by_month.at(202402)[2].rectangles() == 0, "zero month");
    Frame a, b;
    for (auto& [m, boards] : by_month) {
        a.include(boards[2]);
        b.include(boards[1]);
    }
    auto r = a.fields(), z = b.fields();
    check(r["d_lo"] == 1 && r["month_mean_lo"] == 1 && r["rect_months"] == 1 &&
          r["eligible_months"] == 2 && r["rect_answer"] == 2 && r["outside_answer"] == 2, "summary");
    check(std::isnan(z["d_lo"]) && std::isnan(z["month_mean_hi"]) && z["outside_share"] == 1,
          "zero denominator");
    x.push_back(x[0]);
    expect_throw([&] { compute(x, 1); });
    x.pop_back();
    x[0].date = 20240230;
    expect_throw([&] { compute(x, 0); });
}
} // namespace
int main() try {
    brute(3, 3, 3);
    brute(2, 3, 7);
    separation();
    std::cout << "PASS designs=" << trials << " nonempty=" << rectangular
              << " joint_completions=" << completions << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
