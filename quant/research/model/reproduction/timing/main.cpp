#include "timing.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace fs = std::filesystem;
using namespace timing;
namespace {
struct CSV {
    std::ofstream stream;
    std::string prefix;
    std::vector<std::string> keys;
    CSV(const fs::path& file, std::string leading) : prefix(std::move(leading)) {
        require(!fs::exists(file), "refusing to overwrite existing output");
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream.open(file);
        stream << std::setprecision(18);
    }
    void send(const std::string& lead, const Fields& values) {
        if (keys.empty()) {
            stream << prefix;
            for (auto& [k, v] : values) {
                stream << ',' << k;
                keys.push_back(k);
            }
            stream << '\n';
        }
        require(values.size() == keys.size(), "changed schema");
        stream << lead;
        for (auto& k : keys) {
            stream << ',';
            if (auto value = values.at(k); std::isfinite(value)) stream << value;
        }
        stream << '\n';
    }
};

struct Record {
    std::string_view text;
    std::string_view take() {
        const auto cut = text.find(',');
        auto token = text.substr(0, cut);
        require(!token.empty(), "empty field");
        if (cut != text.npos) {
            text.remove_prefix(cut + 1);
            require(!text.empty(), "trailing comma");
        } else text = {};
        return token;
    }
    template<class T = int> T number(std::size_t digits = 0) {
        auto s = take();
        T v{};
        const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
        require(ec == std::errc{} && p == s.end() && (!digits || s.size() == digits), "numeric field");
        return v;
    }
};
std::vector<Row> read(const fs::path& src, const std::string& window) {
    std::ifstream design(src / (window + "-design.csv"));
    std::ifstream loss(src / (window + "-loss.csv"));
    std::string line, key;
    require(std::getline(design, line) && line == "date,code,local,sign,m,q,s0,tail,actual", "design header");
    require(std::getline(loss, key) && key == "date,code,loss", "loss header");
    std::vector<Row> rows;
    while (std::getline(design, line)) {
        require(bool(std::getline(loss, key)), "missing label");
        Record a{line}, b{key};
        Row r;
        r.date = a.number(8);
        r.code = a.number(6);
        require(r.date == b.number(8) && r.code == b.number(6) && r.code >= 0, "unaligned key");
        const auto day = std::chrono::year(r.date / 10000) / (r.date / 100 % 100) / (r.date % 100);
        require(day.ok() && (window == "H24" ? r.date >= 20240101 && r.date <= 20241231
                                              : r.date >= 20210101 && r.date <= 20231229), "invalid window");
        r.local = a.number();
        r.sign = a.number();
        r.m = a.number<double>();
        r.q = a.number<double>();
        r.s0 = a.number<double>();
        r.tail = a.number<double>();
        r.actual = a.number();
        r.loss = b.number();
        require(a.text.empty() && b.text.empty() && (r.local == 0 || r.local == 1) &&
                r.sign >= -1 && r.sign <= 1 && (r.sign || r.loss != 0), "row flags");
        rows.push_back(r);
    }
    require(!rows.empty() && design.eof() && !std::getline(loss, key) && loss.eof(), "unequal ledgers");
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return std::tie(a.code, a.date) < std::tie(b.code, b.date);
    });
    return rows;
}
void send(const std::string& key, const Aggregate& a, const Counts& pool, CSV& metrics, CSV& controls) {
    metrics.send(key, a.fields(pool));
    for (std::size_t i = 0; i < names.size(); ++i) {
        auto values = a.controls[i].fields(a.total);
        values["n"] = a.total.n;
        values["k"] = a.total.k;
        controls.send(key + "," + names[i], values);
    }
}
} // namespace
int main(int argc, char** argv) try {
    require(argc == 3, "usage: timing_cli PROJECTIONS NEW_OUTPUT_DIRECTORY");
    const fs::path in(argv[1]), out(argv[2]);
    require(fs::create_directory(out), "new directory required");
    const std::string desc = "window,scope,sample,month,level";
    const std::string ids = "window,scope,code,month,level,pool_n,pool_k";
    CSV metrics(out / "summary.csv", desc), controls(out / "controls.csv", desc + ",control");
    CSV detail(out / "strata.csv", ids), swaps(out / "strata_controls.csv", ids + ",control");
    for (const std::string window : {"H24", "E21"}) {
        const auto loaded = read(in, window);
        for (const std::string scope : {"B", "C"}) {
            const auto prefix = window + "," + scope + ",";
            auto group = [&](int code, int month, const Aggregate& a, const Counts& total) {
                std::ostringstream id;
                id << prefix << std::setw(6) << std::setfill('0') << code << ',' << month << ','
                   << (month ? "fund_month" : "fund") << ',' << total.n << ',' << total.k;
                send(id.str(), a, total, detail, swaps);
            };
            auto portion = [&](const std::string& which, int month) {
                std::vector<const Row*> selected;
                selected.reserve(loaded.size());
                for (auto& r : loaded) {
                    if (scope == "B" && !r.local) continue;
                    if ((which == "month" && r.date / 100 != month) ||
                        (which == "drop" && r.date / 100 == month)) continue;
                    selected.push_back(&r);
                }
                const auto pair = analyze(selected, which == "full" ? Callback(group) : Callback{});
                const auto leading = prefix + which + "," + std::to_string(month) + ",";
                send(leading + "fund", pair.fund, pair.fund.total, metrics, controls);
                send(leading + "fund_month", pair.fund_month, pair.fund_month.total, metrics, controls);
            };
            portion("full", 0);
            for (int year = window == "H24" ? 2024 : 2021; year <= (window == "H24" ? 2024 : 2023); ++year) {
                for (int month = 1; month <= 12; ++month) {
                    portion("month", year * 100 + month);
                    portion("drop", year * 100 + month);
                }
            }
            std::cout << window << ' ' << scope << " complete\n";
        }
    }
    for (auto file : {&metrics, &controls, &detail, &swaps}) file->stream.close();
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Timing audit failed: " << e.what() << '\n';
    return 1;
}
