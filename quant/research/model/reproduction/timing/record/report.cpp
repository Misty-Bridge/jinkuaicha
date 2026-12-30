#include "data.hpp"
#include <algorithm>
#include <iomanip>
#include <iostream>

namespace record {
namespace {
struct Table {
    std::ofstream out;
    std::string label;
    std::vector<std::string> order;
    Table(const fs::path& path, std::string id) : label(std::move(id)) {
        require(!fs::exists(path), "output exists");
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(path);
        out << std::setprecision(18);
    }
    void write(const std::string& key, const Fields& fields) {
        if (order.empty()) {
            out << label;
            for (auto& [k, v] : fields) { out << ',' << k; order.push_back(k); }
            out << '\n';
        }
        require(fields.size() == order.size(), "changed fields");
        out << key;
        for (auto& name : order) {
            out << ',';
            auto val = fields.at(name);
            if (std::isfinite(val)) out << val;
        }
        out << '\n';
    }
};
struct Mean {
    I n{};
    R sum{};
    void add(R x) { if (std::isfinite(x)) { ++n; sum += x; } }
    R value() const { return ratio(sum, n); }
};
constexpr std::array side_names{"all", "premium", "discount", "flat"};
constexpr std::array side_values{2, 1, -1, 0};
constexpr std::array tests{"scored_pp", "known_pp", "lower_pp", "upper_pp", "complete_pp", "identified_pp"};
void summarize(const Window& w, const std::string& name, int scope, Table& paired, Table& rates, Table& lengths) {
    const auto lead = name + "," + (scope ? "C," : "B,");
    for (int j = 0; j < 4; ++j) {
        std::map<int, Panel> funds;
        std::map<int, Panel> daily;
        std::map<int, Panel> histories;
        Panel all;
        I known = 0;
        for (auto& [key, r] : w.rows) {
            if (scope == 0 && !r.local) continue;
            all.add(r, side_values[j]);
            funds[r.code].add(r, side_values[j]);
            daily[r.date].add(r, side_values[j]);
            if (r.eligible && (j == 0 || r.side == side_values[j])) {
                known += r.loss != -1;
                if (!j) histories[r.n].add(r, 2);
            }
        }
        require(w.days.size() == daily.size(), "incomplete date panel");
        const auto prefix = lead + side_names[j];
        auto fields = all.paired();
        fields["eligible_known"] = known;
        fields["record_rate_lo"] = ratio(all.records, all.good);
        fields["record_rate_hi"] = ratio(all.records + all.good - known, all.good);
        paired.write(prefix, fields);
        if (j == 0)
            for (auto& [n, group] : histories) lengths.write(lead + std::to_string(n), group.paired());
        for (int i = 0; i < 2; ++i) {
            const auto& a = all.picked[i];
            Mean fund_cover, fund_coverage_all, fund_accuracy, fund_low, fund_high;
            Mean day_accuracy, day_low, day_high;
            for (auto& [code, p] : funds) {
                auto& c = p.picked[i];
                fund_cover.add(ratio(c.n, p.good));
                fund_coverage_all.add(ratio(c.n, p.total));
                fund_accuracy.add(ratio(c.known() - c.errors, c.known()));
                fund_low.add(ratio(c.known() - c.errors, c.n));
                fund_high.add(ratio(c.n - c.errors, c.n));
            }
            for (auto& [date, p] : daily) {
                auto& c = p.picked[i];
                day_accuracy.add(ratio(c.known() - c.errors, c.known()));
                day_low.add(ratio(c.known() - c.errors, c.n));
                day_high.add(ratio(c.n - c.errors, c.n));
            }
            Fields f{{"total", all.total}, {"eligible", all.good}, {"eligible_known", known},
                     {"coverage_eligible", ratio(a.n, all.good)}, {"coverage_all", ratio(a.n, all.total)},
                     {"wrong_per100_all_lo", ratio(100 * a.errors, all.total)},
                     {"wrong_per100_all_hi", ratio(100 * (a.errors + a.miss), all.total)},
                     {"wrong_per100_eligible_lo", ratio(100 * a.errors, all.good)},
                     {"wrong_per100_eligible_hi", ratio(100 * (a.errors + a.miss), all.good)},
                     {"funds", funds.size()}, {"eligible_funds", fund_cover.n}, {"answer_funds", fund_low.n},
                     {"known_funds", fund_accuracy.n}, {"never_funds", I(funds.size()) - fund_low.n},
                     {"fund_mean_coverage_all", fund_coverage_all.value()},
                     {"fund_mean_coverage_eligible", fund_cover.value()}, {"fund_mean_acc_known", fund_accuracy.value()},
                     {"fund_mean_acc_lo", fund_low.value()}, {"fund_mean_acc_hi", fund_high.value()},
                     {"days", daily.size()}, {"zero_days", I(daily.size()) - day_low.n}, {"known_days", day_accuracy.n},
                     {"day_mean_acc_known", day_accuracy.value()}, {"day_mean_acc_lo", day_low.value()},
                     {"day_mean_acc_hi", day_high.value()}};
            a.append(f, "answer_");
            rates.write(prefix + (i == 0 ? ",z" : ",strict"), f);
        }
    }
}
void equal_count(const Window& w, const std::string& name, int scope, Table& daily, Table& summary) {
    for (int comp = 0; comp < 2; ++comp) {
        std::map<int, MatchDay> days;
        for (int d : w.days) days.try_emplace(d);
        for (auto& [key, r] : w.rows)
            if (scope || r.local) days.at(r.date).add(r, scope, comp);
        std::string prefix = name + "," + (scope ? "C," : "B,") + (comp ? "tail," : "z,");
        std::map<std::string, std::vector<R>> values;
        Fields counts{{"calendar", days.size()}, {"exchange_days", 0}};
        for (auto& [date, d] : days) {
            auto f = d.fields();
            daily.write(prefix + std::to_string(date), f);
            for (const auto& k : tests) values[k].push_back(f.at(k));
            counts["exchange_days"] += d.added.n > 0;
            for (auto& [key, value] : f) if (!key.ends_with("_pp")) counts[key] += value;
        }
        for (auto& [method, series] : values) {
            auto m = evaluate(series, w.draws);
            Fields out(counts);
            out.insert({{"effective", m.n}, {"exploratory_lt250", m.n < 250},
                        {"mean_pp", m.avg}, {"block_lo_pp", m.lo}, {"block_hi_pp", m.hi},
                        {"valid_resamples", m.valid}, {"empty_resamples", m.empty}});
            summary.write(prefix + method, out);
        }
    }
}
} // namespace

void report(const fs::path& dir, const All& data) {
    const auto out = dir / "tables";
    require(fs::create_directory(out), "new results directory required");
    Table paired(out / "paired.csv", "window,scope,side");
    Table rates(out / "rates.csv", "window,scope,side,policy");
    Table lengths(out / "by_n.csv", "window,scope,history_n");
    Table daily(out / "daily.csv", "window,scope,control,date");
    Table summary(out / "matched.csv", "window,scope,control,method");
    Table violations(out / "exceptions.csv", "window,date,code");
    for (auto& [name, w] : data) {
        for (int scope = 0; scope < 2; ++scope) {
            summarize(w, name, scope, paired, rates, lengths);
            equal_count(w, name, scope, daily, summary);
        }
        for (auto& [key, r] : w.rows)
            if (r.loss == 1 && r.strict && r.current <= r.maximum)
                violations.write(name + "," + std::to_string(r.date) + "," + std::to_string(r.code),
                                 {{"m", r.m}, {"max_abs", r.maximum}, {"current", r.current}});
    }
    if (violations.order.empty()) violations.out << "window,date,code,current,m,max_abs\n";
    for (auto* t : {&paired, &rates, &lengths, &daily, &summary, &violations}) t->out.close();
}
} // namespace record

int main(int argc, char** argv) try {
    using namespace record;
    require(argc == 3, "usage: record_cli select|score DIRECTORY");
    const auto dir = fs::canonical(argv[2]);
    auto dataset = design(dir);
    std::string mode = argv[1];
    if (mode == "select") lock(dir, dataset);
    else {
        require(mode == "score", "mode");
        attach(dir, dataset);
        report(dir, dataset);
    }
    std::cout << "PASS " << mode << " " << dataset.size() << " windows\n";
    return 0;
} catch (const std::exception& e) {
    std::cerr << "Record audit rejected: " << e.what() << '\n';
    return 1;
}
