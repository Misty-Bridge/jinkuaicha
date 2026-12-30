#include "exchange.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string_view>
#include <tuple>

using namespace exchange;
namespace fs = std::filesystem;
namespace {
constexpr auto header = "window,date,code,board,local,actual,h_B,w_B,h_C,w_C";
constexpr std::array labels{"ETF", "LOF", "ALL"};
struct Reader {
    std::ifstream stream;
    std::string line;
    std::string_view text;
    Reader(const fs::path& f, const std::string& expected) : stream(f) {
        check(std::getline(stream, line) && expected == line, "file or header mismatch");
    }
    bool more() {
        check(text.empty(), "unconsumed fields");
        if (!std::getline(stream, line)) {
            check(stream.eof(), "read failed");
            return false;
        }
        text = line;
        return true;
    }
    std::string_view get() {
        const auto pos = text.find(',');
        auto v = text.substr(0, pos);
        check(!v.empty(), "missing field");
        if (pos == text.npos) text = {};
        else {
            text.remove_prefix(pos + 1);
            check(!text.empty(), "trailing delimiter");
        }
        return v;
    }
    int integer(int length = 0) {
        auto v = get();
        int result{};
        const auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), result);
        check(ec == std::errc{} && p == v.end() && (!length || v.size() == unsigned(length)), "integer field");
        return result;
    }
};
using Data = std::map<std::string, std::vector<Cell>>;
using Calendar = std::map<std::string, std::pair<int, int>>;
std::pair<Calendar, Data> read(const fs::path& d) {
    Calendar windows;
    Data rows;
    Reader index(d / "windows.csv", "window,from_year,to_year");
    while (index.more()) {
        auto name = std::string(index.get());
        const int first = index.integer(), last = index.integer();
        check(first <= last && first >= 1900 && last < 2100 && name.size() <= 20, "year interval");
        check(windows.emplace(name, std::pair(first, last)).second, "duplicate window");
    }
    Reader file(d / "design.csv", "window,date,code,board,local,actual");
    while (file.more()) {
        const auto name = std::string(file.get());
        const auto [start, end] = windows.at(name);
        auto& r = rows[name];
        const int date = file.integer(8), code = file.integer(6);
        auto board = file.get();
        check(board == "ETF" || board == "LOF", "unknown board");
        check(date / 10000 >= start && date / 10000 <= end, "date outside window");
        check(r.empty() || std::tie(r.back().date, r.back().code) < std::tie(date, code), "row order");
        r.push_back({date, code, int(board == "LOF"), file.integer(), file.integer()});
    }
    check(!windows.empty() && rows.size() == windows.size(), "empty or missing projection");
    for (auto& [name, cells] : rows) {
        compute(cells, 0);
        compute(cells, 1);
    }
    return {windows, rows};
}
void emit(std::ostream& s, const std::string& name, const Cell& r) {
    s << name << ',' << r.date << ',' << std::setfill('0') << std::setw(6) << r.code << ','
      << labels[r.board] << ',' << r.local << ',' << r.a << ',';
    if (r.local) s << r.h[0] << ',' << r.h[0] * (1 - 2 * r.a);
    else s << ',';
    s << ',' << r.h[1] << ',' << r.h[1] * (1 - 2 * r.a);
}
void attach(const fs::path& d, Data& data) {
    Reader loss(d / "loss.csv", "window,date,code,loss");
    std::ifstream weights(d / "weights.csv");
    std::string line;
    check(std::getline(weights, line) && line == header, "weights missing");
    for (auto& [name, rows] : data) {
        for (auto& r : rows) {
            std::ostringstream expected;
            emit(expected, name, r);
            check(std::getline(weights, line) && expected.str() == line, "weights changed");
            check(loss.more() && loss.get() == name && loss.integer(8) == r.date &&
                  loss.integer(6) == r.code, "loss alignment");
            r.loss = loss.integer();
        }
    }
    check(!loss.more() && !std::getline(weights, line) && weights.eof(), "extra labels or weights");
}

void output(std::ofstream& out, const Calendar& windows, const Data& data) {
    out << "window,scope,board,sample,month";
    for (const auto& [key, value] : Frame{}.fields()) out << ',' << key;
    out << '\n' << std::setprecision(18);
    for (auto& [label, cells] : data) {
        auto [first, last] = windows.at(label);
        for (int scope = 0; scope <= 1; ++scope) {
            const auto by_month = months(cells, scope, first, last);
            for (int board = 0; board < 3; ++board) {
                auto line = [&](std::string_view sample, int month) {
                    Frame f;
                    for (const auto& [m, values] : by_month) {
                        if ((sample == "month" && month != m) || (sample == "drop" && month == m)) continue;
                        f.include(values[board]);
                    }
                    out << label << ',' << (scope ? 'C' : 'B') << ',' << labels[board] << ',' << sample
                        << ',' << month;
                    for (const auto& [key, v] : f.fields()) {
                        out << ',';
                        if (std::isfinite(v)) out << v;
                    }
                    out << '\n';
                };
                line("full", 0);
                for (auto& [m, v] : by_month) {
                    line("month", m);
                    line("drop", m);
                }
            }
        }
    }
}
} // namespace

int main(int argc, char** argv) try {
    check(argc == 3, "usage: exchange_cli weights|score RUN_DIRECTORY");
    const std::string mode = argv[1];
    check(mode == "weights" || mode == "score", "unknown mode");
    const fs::path dir = argv[2];
    auto [windows, data] = read(dir);
    if (mode == "score") attach(dir, data);
    const auto path = dir / (mode == "score" ? "metrics.csv" : "weights.csv");
    check(!fs::exists(path), "refusing to overwrite");
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(path);
    if (mode == "weights") {
        out << header << '\n';
        for (auto& [name, rows] : data) {
            for (auto& r : rows) {
                emit(out, name, r);
                out << '\n';
            }
        }
    } else output(out, windows, data);
    out.close();
    std::cout << "PASS " << mode << " " << data.size() << " windows\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Local exchange rejected: " << e.what() << '\n';
    return 1;
}
