// Unit and source identity checks against the production quote decoder.
#include "jkc/ingest/realtime.hpp"

#include <array>
#include <cmath>
#include <iostream>
#include <string>
#include <utility>

namespace {
using namespace jkc;
using namespace jkc::ingest;
using Fields = std::array<std::string, 51>;

Fields sample() {
    Fields f{};
    f[0] = "1";
    f[1] = "synthetic";
    f[2] = "160201";
    f[3] = "1.10";
    f[4] = "1.00";
    f[5] = "1.05";
    f[6] = "1200";
    f[30] = "20241224150500";
    f[32] = "10";
    f[33] = "1.12";
    f[34] = "1.00";
    f[35] = "1.10/1200/132000.75";
    f[37] = "13";
    return f;
}

std::string encode(const Fields& f) {
    std::string text = "v_sz" + f[2] + "=\"";
    for (std::size_t i = 0; i < f.size(); ++i) {
        if (i) text += '~';
        text += f[i];
    }
    return text + "\";";
}

void check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
}

int cases = 0;
Json decode(Fields input, const char* label) {
    ++cases;
    auto peer = sample();
    peer[2] = "160202";
    auto rows = qt_rows(encode(input) + "\n" + encode(peer), {"160201", "160202"});
    check(rows.size() == 2 && traded(rows.at("160202")), label);
    return rows.at("160201");
}

void invalid(const char* label, std::initializer_list<std::pair<int, std::string>> changes) {
    auto f = sample();
    for (const auto& [pos, value] : changes) f.at(pos) = value;
    auto q = decode(f, label);
    check(q.value("rejected", false) && !traded(q) && !q.contains("realtime_price"), label);
}

void test_quotes() {
    auto f = sample();
    auto exact = decode(f, "exact yuan");
    check(traded(exact) && exact.at("amount_source") == "qt_35_cny" &&
          exact.at("realtime_amount") == 132000.75, "exact yuan must take precedence");
    f[35].clear();
    auto coarse = decode(f, "ten-thousand yuan");
    check(traded(coarse) && coarse.at("amount_source") == "qt_37_wan" &&
          coarse.at("realtime_amount") == 130000, "coarse amount unit");
    f[37].clear();
    auto missing = decode(f, "unknown amount");
    check(traded(missing) && missing.at("realtime_amount").is_null(), "do not invent turnover");

    f[6] = "79";
    f[33] = "1.2499";
    f[37] = "0";
    auto rounded = decode(f, "strictly below rounding boundary");
    check(traded(rounded) && rounded.at("realtime_amount").is_null() &&
          rounded.at("amount_source") == "qt_37_rounded_zero", "coarse zero is not measured zero");
    f[35] = "1.10/79/8690.50";
    auto small = decode(f, "small measured turnover");
    check(traded(small) && small.at("realtime_amount") == 8690.50, "preserve precise small trade");
    f[35] = "0/0/0";
    f[6] = f[5] = f[33] = f[34] = "0";
    auto idle = decode(f, "explicit zero volume");
    check(!traded(idle) && idle.at("volume") == 0 && idle.at("realtime_amount") == 0 &&
          idle.at("is_suspended").is_null(), "no-trade reference cannot be a suspension or a sale");

    invalid("zero beyond rounding unit", {{35, ""}, {37, "0"}});
    invalid("zero exactly at rounding unit", {{35, ""}, {6, "79"}, {33, "1.2500"}, {37, "0"}});
    invalid("rounded quote with negative turnover", {{35, ""}, {37, "-1"}});
    invalid("exact zero on positive volume", {{35, "1.10/1/0"}, {6, "1"}, {37, "0"}});
    invalid("different lot count", {{35, "1.10/1201/132000.75"}});
    invalid("different last price", {{35, "1.11/1200/132000.75"}});
    invalid("incompatible amount sources", {{37, "12"}});
    invalid("fractional lots", {{6, "1.5"}, {35, ""}});
    invalid("missing volume cannot imply no trade", {{6, ""}, {35, ""}, {37, "0"}});
    invalid("zero volume positive amount", {{6, "0"}, {35, ""}});
    invalid("positive volume no price", {{3, ""}, {35, ""}});
    invalid("truncated tuple", {{35, "1.10/1200"}});
    invalid("close higher than high", {{33, "1.09"}});
    invalid("open lower than low", {{5, "0.99"}});
    invalid("negative range", {{34, "-0.1"}});
}
} // namespace

int main() {
    try {
        test_quotes();
        std::cout << "wire checks passed " << cases << '\n';
        return 0;
    } catch (const std::exception&) {
        std::cerr << "wire check failed at synthetic case " << cases << '\n';
        return 1;
    }
}
