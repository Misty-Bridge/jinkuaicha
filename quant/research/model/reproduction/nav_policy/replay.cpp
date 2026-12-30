// Rebuild the paired history from pure NAV releases and historical internal
// projections. No intraday data or target adjudications are input to this task.
#include "io.hpp"
using namespace navtrial;
using namespace std::chrono;
constexpr auto marks_header =
    "board,local,code,date,release,version,base_date,base_known,lag,anchor,reason,cls,lo,hi,"
    "q_n,q_last_visible,q_first,q_last,q,qh,mae,log_low,log_high,r_n,median,r,net,net_give";
sys_days civil(int d) {
    year_month_day y{year(d / 10000), month(d / 100 % 100), day(d % 100)};
    check(y.ok(), "calendar");
    return sys_days(y);
}
int number(sys_days d) {
    year_month_day y{d};
    return int(y.year()) * 10000 + unsigned(y.month()) * 100 + unsigned(y.day());
}
Clock stamp(int d, int t) { return Clock(d) * 1000000 + t; }
Clock unlock(int d) { return stamp(number(civil(d) + days(1)), 80000); }
struct Label { double value; int event; Clock visible; int verified; };
struct Pending {
    int base{}, date{};
    double point{}, anchor{};
    std::string version;
    bool answered{};
};
struct Fund {
    Rolling tape{Evidence::scenario};
    std::map<int,Label> labels;
    std::deque<double> risks;
    int last{}, board{-1}, local{-1};
    Clock release{};
    std::string version;
    Pending prior;
    int seq{};

    void reveal(Clock now, std::map<std::string,I>& a, int code, std::ofstream& pairs) {
        if (!prior.date) return;
        const auto p = std::move(prior);
        prior = {};
        check(unlock(p.date) <= now, "premature prior");
        auto it = labels.find(p.date);
        if (it == labels.end()) { ++a["pair_no_label"]; return; }
        for (auto j = labels.upper_bound(p.base); j != labels.end() && j->first <= p.date; ++j) {
            check(j->second.visible <= now, "unavailable action");
            if (j->second.event) { ++a["pair_excluded_event"]; return; }
        }
        const auto& y = it->second;
        check(tape.reveal({stamp(p.date,150500), y.visible, p.point, p.anchor, y.value, p.version,
                           Evidence::scenario}, now), "repeat pair");
        ++a["pairs"];
        ++seq;
        if (pairs.is_open()) {
            pairs << std::setw(6) << std::setfill('0') << code << ',' << seq << ',' << stamp(p.date,150500)
                  << ',' << y.visible << ',' << now << ',' << p.version << ',' << p.base << ',' << p.anchor
                  << ',' << p.point << ',' << bps(y.value,p.point) << ',' << bps(p.anchor,y.value) << '\n';
        }
        if (!p.answered) ++a["pairs_from_original_nonanswers"];
        if (number(civil(p.date) + days(1)) != now / 1000000) ++a["pairs_across_breaks"];
    }
};
using Audit = std::map<std::string,std::map<std::string,I>>;
void replay(const fs::path& path, char tag, bool writing) {
    auto file = [&](const char* suffix) { return path / (std::string(1,tag) + suffix); };
    Audit audit;
    std::map<int,Fund> funds;
    std::map<int,int> grid;
    Reader cal(file(".calendar"), "date,idx");
    while (cal.next()) {
        const int d = cal.num(), i = cal.num();
        check(i == int(grid.size()) && grid.emplace(d, i).second, "calendar order");
    }
    Reader hist(file(".ledger"), "code,date,nav,event,visible,verified");
    while (hist.next()) {
        const int code = hist.num(), date = hist.num();
        Label l{hist.num<double>(), hist.num(), hist.num<Clock>(), hist.num()};
        check(l.visible == unlock(date) && positive(l.value) &&
              funds[code].labels.emplace(date, l).second, "prior");
    }
    std::vector<Decision> out;
    Reader src(file(".marks"), marks_header);
    std::ofstream pairs;
    if (writing) {
        pairs = output(file(".pairs"));
        pairs << "code,seq,decision,visible,asof,version,base,anchor,point,signed_cls,signed_carry\n";
    }
    I rows = 0;
    while (src.next()) {
        ++rows;
        Decision x;
        x.board = src.num(); x.local = src.num(); x.code = src.num(); x.date = src.num();
        int d = x.date;
        const auto now = stamp(d, 150500);
        Clock release = src.num<Clock>();
        x.version = src.token(); x.base = src.num(); x.known = src.num<Clock>(); x.lag = src.num();
        x.anchor = src.num<double>(); x.reason = src.token(); x.point = src.num<double>();
        const auto lo = src.num<double>(), hi = src.num<double>();
        auto& f = funds[x.code];
        verify(d > f.last && grid.contains(d), "order", d);
        auto win = window(tag, d);
        auto& a = audit[win.empty() ? "warm" : win];
        ++a["rows"];
        if (f.board >= 0) verify(f.board == x.board && f.local == x.local, "fund identity", d);
        f.last = d; f.board = x.board; f.local = x.local;
        const auto t = civil(d);
        verify(release == stamp(number(t - days(weekday(t).c_encoding())), 180000) && release < now,
               "weekly release", d);
        if (f.release != release) {
            ++a["weekly_artifacts"];
            f.release = release; f.version = x.version;
        } else verify(f.version == x.version, "weekly revision", d);
        if (positive(x.point)) {
            verify(x.version.size() == 64 && x.version.find_first_not_of("0123456789abcdef") == x.version.npos,
                   "version", d);
            ++a["internal_points"];
        }
        ++a["reason_" + x.reason];
        verify(x.known <= now && x.base < d, "future anchor", d);
        if (tag == 'D') {
            // Only the prior table was delivered for the development vintage.
            // A missing prior is a gap in verification, not a zero NAV.
            verify(x.known == (x.base ? unlock(x.base) : 0), "development clock", d);
            if (x.base) {
                if (!grid.contains(x.base)) ++a["development_base_outside_grid"];
                else if (grid.at(d) - grid.at(x.base) != x.lag) ++a["development_lag_mismatch"];
                auto it = f.labels.find(x.base);
                if (it == f.labels.end()) ++a["development_base_unmatched"];
                else if (it->second.value != x.anchor) ++a["development_anchor_disagreement"];
                else ++a["development_base_matched"];
            }
        } else {
            // The last NAV of any calendar day wins before checking whether
            // its date belongs to the trading grid. No silent backfilling.
            auto before = f.labels.lower_bound(d);
            if (before == f.labels.begin()) {
                verify(!x.base && !x.known && !positive(x.anchor), "missing anchor", d);
            } else {
                --before;
                const auto [base, item] = *before;
                verify(item.visible <= now && item.visible == x.known && item.value == x.anchor,
                       "latest anchor", d);
                if (!grid.contains(base)) {
                    verify(!x.base && x.lag == 0 && !positive(x.point), "off-grid", d);
                    ++a["off_grid"];
                } else {
                    verify(x.base == base && grid.at(d) - grid.at(base) == x.lag, "lag", d);
                    if (item.verified) ++a["anchor_proven"];
                    if (item.event) ++a["anchor_event_day"];
                }
            }
        }
        x.carry = x.base && x.known > 0 && positive(x.anchor) && x.lag >= 1;
        if (x.carry) {
            if (x.lag > 5) ++a["stale"];
            else if (x.lag > 1) ++a["lag_2_to_5"];
            else ++a["lag_1"];
            if (number(civil(x.base) + days(1)) < d) ++a["anchor_calendar_break"];
        }
        verify(!positive(x.point) || (x.carry && x.lag <= 5), "invalid internal anchor", d);
        f.reveal(now, a, x.code, pairs);
        x.seq = f.seq;
        auto& s = x.s;
        s = f.tape.before(now);
        verify(s.n == src.num(), "history count", d);
        verify(s.revealed == src.num<Clock>(), "last visible", d);
        verify(s.first == src.num<Clock>() && s.last == src.num<Clock>(), "history endpoints", d);
        verify(same(s.q, src.num<double>()), "q", d);
        verify(same(s.qh, src.num<double>()), "anchor q", d);
        verify(same(s.avg, src.num<double>()), "mean absolute", d);
        verify(same(s.low, src.num<double>()) && same(s.high, src.num<double>()), "tails", d);
        const auto mr = ml08::selective::median({f.risks.begin(), f.risks.end()});
        verify(int(f.risks.size()) == src.num() && same(mr, src.num<double>()), "prior R", d);
        const auto r = ml08::selective::nav_score(x.point, lo, hi, s.q, s.qh, mr);
        verify(same(r.R, src.num<double>()), "original R", d);
        verify(r.status == src.token() && int(r.answer) == src.num(), "original answer", d);
        if (std::isfinite(r.R)) {
            f.risks.push_back(r.R);
            if (f.risks.size() > 126) f.risks.pop_front();
        }
        x.risk = r.R;
        x.answer = r.answer;
        x.ready = r.status == "ok" || r.status == "anchor_limit" || r.status == "median_limit";
        ++a["orig_" + r.status];
        const bool valid = positive(x.point) && x.carry && x.lag <= 5;
        x.simple_ready = valid && s.n >= 60 && s.previous >= 60;
        x.simple = x.simple_ready && passes(s.avg, s.carry, s.median);
        ++a[!valid ? "simple_no_point" : s.n < 60 ? "simple_short_pairs" :
              s.previous < 60 ? "simple_short_means" : !(s.avg < s.carry) ? "simple_anchor_limit" :
              x.simple ? "simple_ok" : "simple_median_limit"];
        if (x.simple_ready && s.avg == s.median) ++a["median_tie"];
        if (x.simple_ready && s.avg == s.carry) ++a["carry_tie"];
        if (x.ready != x.simple_ready) ++a["qualification_difference"];
        if (x.ready) verify(std::isfinite(x.risk) && valid && s.n >= 60, "eligibility", d);
        f.tape.close_day(now, valid);
        if (valid) f.prior = {x.base, d, x.point, x.anchor, x.version, x.answer};
        if (!win.empty()) out.push_back(std::move(x));
        ++a["exact_reference"];
    }
    std::sort(out.begin(), out.end(), [](const Decision& x, const Decision& y) {
        return std::tie(x.date,x.code) < std::tie(y.date,y.code);
    });
    for (int j = 0; j < 2; ++j) {
        std::map<std::pair<int,int>,std::vector<Decision*>> groups;
        for (auto& x : out) if (j || x.local) {
            auto& g = groups[{x.date,x.board}];
            if (x.ready) g.push_back(&x);
        }
        for (auto& [k,g] : groups) rank(g, j);
    }
    if (writing) {
        pairs.close();
        auto choices = output(file(".choices"));
        choices << choice_header << '\n';
        for (const auto& x : out) emit(choices, tag, x);
        choices.close();
        auto report = output(file(".audit"));
        report << "window,key,count\n";
        for (const auto& [w, counts] : audit) for (const auto& [key,n] : counts)
            report << w << ',' << key << ',' << n << '\n';
        report.close();
    }
    std::cout << tag << " exact reconstruction " << rows << " rows, " << out.size()
              << " evaluation opportunities.\n" << std::flush;
}
int main(int argc, char** argv) try {
    check(argc == 3, "nav_replay check|lock DIRECTORY");
    std::string mode = argv[1];
    fs::path root = argv[2];
    check(fs::is_regular_file(root / "projection.json"), "missing projection");
    check(mode == "check" || (mode == "lock" && fs::is_regular_file(root / "engine.json") &&
                            !fs::exists(root / "locked-decisions.json")), "unlocked engine");
    for (char c : std::string("HESD")) replay(root,c,mode == "lock");
    return 0;
} catch (const std::exception& e) {
    std::cerr << "ERROR " << e.what() << '\n'; return 1;
}
