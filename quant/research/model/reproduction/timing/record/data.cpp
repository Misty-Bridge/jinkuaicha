#include "data.hpp"
#include <algorithm>
#include <charconv>
#include <iomanip>
#include <sstream>

namespace record {
namespace {
struct Input {
    std::ifstream file;
    std::string line;
    std::string_view tail;
    Input(const fs::path& path, std::string_view schema) : file(path) {
        require(std::getline(file, line) && schema == line, "invalid file or header");
    }
    bool next() {
        require(tail.empty(), "extra input field");
        if (!std::getline(file, line)) {
            require(file.eof(), "read failure");
            return false;
        }
        tail = line;
        return true;
    }
    std::string_view pop(char sep = ',') {
        auto end = tail.find(sep);
        auto col = tail.substr(0, end);
        require(!col.empty(), "empty input field");
        if (end != tail.npos) tail.remove_prefix(end + 1);
        else tail = {};
        return col;
    }
    template<class T = int> T num(char sep = ',') {
        T value{};
        auto x = pop(sep);
        auto [p, err] = std::from_chars(x.data(), x.data() + x.size(), value);
        require(p == x.end() && err == std::errc{}, "number format");
        return value;
    }
};
constexpr auto header = "window,date,code,eligible,n,max_abs,z,old,strict,b_n,b_k,b_chosen,b_z,b_tail,c_n,c_k,c_chosen,c_z,c_tail";
void line(std::ostream& os, const std::string& win, const Row& r) {
    os << std::setprecision(17) << win << ',' << r.date << ',' << std::setfill('0') << std::setw(6) << r.code
       << ',' << r.eligible << ',' << r.n << ',';
    if (r.eligible) os << r.maximum << ',' << r.z;
    else os << ',';
    os << ',' << r.old << ',' << r.strict;
    for (auto& m : r.masks) os << ',' << m.n << ',' << m.k << ',' << m.chosen << ',' << m.z_top << ',' << m.tail_top;
}
void histories(const fs::path& root, const fs::path& dir, All& windows) {
    Input index(dir / "history.csv", "window,kind,path");
    while (index.next()) {
        auto name = std::string(index.pop());
        auto kind = index.pop();
        auto path = fs::path(index.pop());
        const bool pending = kind == "pending";
        require(pending || kind == "archive", "history style");
        require(path.is_relative() && path.lexically_normal() == path && *path.begin() != ".." &&
                path.filename() == (pending ? "pending.csv" : "archive.csv"), "history path");
        auto& w = windows.at(name);
        Input f(root / path, pending ? "code,date,errors" : "date,code,n,residuals");
        while (f.next()) {
            const int first = f.num(), second = f.num();
            int date = pending ? second : first, code = pending ? first : second;
            auto it = w.rows.find({date, code});
            if (it == w.rows.end() || !it->second.eligible) {
                f.tail = {};
                continue;
            }
            auto& r = it->second;
            require(pending || f.num() == r.n, "archive length");
            std::array<double, 126> buffer;
            std::size_t count = 0;
            while (!f.tail.empty()) {
                require(count < buffer.size(), "history overflow");
                buffer[count++] = f.num<double>(';');
            }
            select(r, std::span(buffer).first(count));
        }
    }
}
} // namespace

All design(const fs::path& dir) {
    All data;
    Input f(dir / "design.csv", "window,date,code,board,local,eligible,sign,n,m,q,tail");
    while (f.next()) {
        auto& win = data[std::string(f.pop())];
        Row r;
        r.date = f.num();
        r.code = f.num();
        r.board = f.num();
        r.local = f.num();
        auto flag = f.num();
        require((flag == 0 || flag == 1) && (r.local == 0 || r.local == 1) &&
                (r.board == 0 || r.board == 1), "bad scope");
        r.eligible = flag;
        r.side = f.num();
        r.n = f.num();
        r.m = f.num<double>();
        r.q = f.num<double>();
        r.tail = f.num<double>();
        require(win.rows.emplace(std::pair(r.date, r.code), r).second, "duplicate design row");
        win.days.insert(r.date);
    }
    require(!data.empty(), "empty package");
    histories(dir.parent_path().parent_path().parent_path() / "evaluation", dir, data);
    for (auto& [key, win] : data) {
        for (int scope = 0; scope < 2; ++scope) {
            std::map<std::pair<int, int>, Slice> groups;
            for (auto& [_, r] : win.rows) {
                require(r.eligible == r.loaded, "missing history for eligible row");
                if (r.eligible && (scope || r.local)) groups[{r.date, r.board}].push_back(&r);
            }
            for (auto& [key0, group] : groups) rank(group, scope);
        }
    }
    return data;
}
void lock(const fs::path& dir, const All& data) {
    auto path = dir / "selection.csv";
    require(!fs::exists(path), "do not overwrite selection");
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(path);
    out << header << '\n';
    for (const auto& [key, w] : data) {
        for (const auto& [_, r] : w.rows) {
            line(out, key, r);
            out << '\n';
        }
    }
    out.close();
}
void attach(const fs::path& dir, All& data) {
    Input outcome(dir / "loss.csv", "window,date,code,loss,absolute_error");
    std::ifstream selected(dir / "selection.csv");
    std::string raw;
    require(std::getline(selected, raw) && raw == header, "missing selection");
    for (auto& [key, w] : data) {
        for (auto& [_, r] : w.rows) {
            std::ostringstream expected;
            line(expected, key, r);
            require(std::getline(selected, raw) && raw == expected.str(), "changed selection");
            require(outcome.next() && outcome.pop() == key && outcome.num() == r.date &&
                    outcome.num() == r.code, "outcome mismatch");
            r.loss = outcome.num();
            r.current = outcome.num<double>();
            require(r.loss >= -1 && r.loss <= 1 && (r.eligible || r.loss == -1), "loss domain");
        }
        Input starts(dir / (key + "-starts.csv"), "start_indices");
        while (starts.next()) {
            auto& indices = w.draws.emplace_back();
            while (!starts.tail.empty()) indices.push_back(starts.num(';'));
        }
    }
    require(!outcome.next() && !std::getline(selected, raw) && selected.eof(), "trailing outcomes");
}
} // namespace record
