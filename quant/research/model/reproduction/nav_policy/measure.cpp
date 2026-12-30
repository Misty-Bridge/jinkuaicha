#include "stats.hpp"
using namespace navtrial;

using Rows = std::vector<Decision>;
using Sample = std::vector<const Decision*>;
void load_sample(const fs::path& root, char tag, std::map<std::string,Rows>& data) {
    Reader choices(root / (std::string(1,tag)+".choices"), choice_header);
    Reader labels(root / (std::string(1,tag)+".outcomes"), "code,date,state,nav");
    while (choices.next()) {
        check(labels.next(), "missing outcome row");
        auto w = std::string(choices.token());
        auto& x = data[w].emplace_back();
        auto i = [&]() { return choices.num(); };
        auto v = [&]() { return choices.num<double>(); };
        x.date=i(); x.code=i(); x.board=i(); x.local=i(); x.version=choices.token(); x.base=i();
        x.known=choices.num<Clock>(); x.lag=i(); x.anchor=v(); x.point=v(); x.reason=choices.token();
        auto& s = x.s;
        s.n=i(); s.q=v(); s.qh=v(); s.avg=v(); s.carry=v(); s.previous=i(); s.median=v();
        x.risk=v(); x.ready=i(); x.answer=i(); x.simple_ready=i(); x.simple=i(); x.carry=i(); x.verified=i();
        s.low=v(); s.high=v(); s.carry_low=v(); s.carry_high=v();
        for (auto& m : x.masks) m={i(),i(),i(),i()};
        x.seq=i();
        check(labels.num() == x.code && labels.num() == x.date && w == window(tag,x.date), "outcome alignment");
        x.state=labels.token(); x.realized=labels.num<double>();
        check((x.state=="ok") == positive(x.realized) && x.seq >= s.n, "invalid outcome or sequence");
    }
    check(!labels.next(), "stray outcome");
}
struct Split {
    std::vector<int> dates, codes;
    std::map<int,int> day_index, fund_index;
    Sample all;
    Split(const Rows& input, int scope) {
        for (const auto& x : input) if (scope || x.local) {
            if (!day_index.contains(x.date)) {
                day_index[x.date]=int(dates.size()); dates.push_back(x.date);
            }
            if (!fund_index.contains(x.code)) {
                fund_index[x.code]=int(codes.size()); codes.push_back(x.code);
            }
            all.push_back(&x);
        }
        check(!all.empty() && dates.size()*codes.size() == all.size() &&
              std::is_sorted(dates.begin(),dates.end()), "unbalanced panel");
    }
};
struct Tables {
    std::ofstream summary, groups, effects, exchanges;
    explicit Tables(const fs::path& dest) : summary(output(dest/"summary.csv")), groups(output(dest/"groups.csv")),
        effects(output(dest/"changes.csv")), exchanges(output(dest/"matching.csv")) {
        summary << "window,scope,view,policy,weight";
        Cell::header(summary);
        summary << ",days,zero_answer_days,zero_output_days,zero_scored_days,funds,never_answer,never_scored"
                   ",groups,nonempty_groups,scored_groups,native_groups,diagnostic_groups,p95_group_mae";
        measure_header(summary);
        summary << '\n';
        groups << "window,scope,view,policy,group,id,full,ready,answers,outputs,scored,native_n,diagnostic_n,"
                  "mae,anchor_same_mae,paired_gain,p95,native_hit,native_width,diagnostic_hit,diagnostic_width\n";
        effects << "window,scope,view,baseline,trial,comparison,calendar,days,draws,gain_bp,lo_bp,hi_bp,under250\n";
        exchanges << "window,scope,date,board,full,ready,k,policy,selected,unchanged,swapped,original_scored,"
                     "trial_scored,unscored_leaving,unscored_entering\n";
    }
    void close() { summary.close(); groups.close(); effects.close(); exchanges.close(); }
};
void matching(const Split& s, int q, const std::string& key, Tables& t) {
    using Count = std::array<int,10>;
    std::map<std::pair<int,int>,std::array<Count,3>> by;
    for (auto x : s.all) {
        auto& b=by[{x->date,x->board}];
        for (int i=0;i<3;++i) {
            auto& c=b[i];
            bool yes=accepted(*x,Method(i+4),q), ok=x->state=="ok";
            ++c[0]; c[1]+=x->ready; c[2]+=x->answer; c[3]+=yes;
            c[4]+=x->answer && yes; c[5]+=!x->answer && yes;
            c[6]+=x->answer && ok; c[7]+=yes && ok;
            c[8]+=!ok && x->answer && !yes; c[9]+=!ok && !x->answer && yes;
        }
    }
    for (const auto& [k,b] : by) for (int i=0;i<3;++i) {
        const auto& c=b[i];
        check(c[2]==c[3] && c[4]+c[5]==c[2], "unequal board count");
        t.exchanges << key << ',' << k.first << ',' << (k.second ? "LOF" : "ETF")
                    << ',' << c[0] << ',' << c[1] << ',' << c[2] << ',' << method_names[i+4];
        for (int j=3;j<10;++j) t.exchanges << ',' << c[j];
        t.exchanges << '\n';
    }
}
void compare(const std::string& key, const Blocks& b, Tables& t, const V& values) {
    auto r=b.estimate(values);
    t.effects << key << ',' << b.n << ',' << r.days << ',' << r.draws << ',' << r.point << ','
              << r.low << ',' << r.high << ',' << (r.days<250) << '\n';
}
void study(const Rows& rows, const std::string& name, int scope, const fs::path& root, Tables& tables) {
    Split s(rows,scope);
    const Blocks b(root / (name+".blocks"), int(s.dates.size()));
    std::string key = name + "," + (scope ? "C" : "B");
    matching(s,scope,key,tables);
    for (int j=0;j<int(view_names.size());++j) {
        const View view=View(j);
        const std::string frame = key + ',' + view_names[j];
        std::map<Method,V> by_day;
        int n_methods = (view == View::shared || view == View::common) ? 4 : 7;
        for (int k=0;k<n_methods;++k) {
            Method p=Method(k);
            const auto prefix=frame + ',' + method_names[k];
            Cell pool;
            std::vector<Cell> day(s.dates.size()), fund(s.codes.size());
            for (auto x : s.all) {
                if (!included(*x,view)) continue;
                auto z=assess(*x,p,scope,view);
                pool.add(*x,z,p);
                day[s.day_index.at(x->date)].add(*x,z,p);
                fund[s.fund_index.at(x->code)].add(*x,z,p);
            }
            auto& daily=by_day[p];
            V paired;
            Equal pooled, dates, codes;
            pooled.add(pool,pool.values());
            auto add=[&](auto& vec, const auto& ids, Equal& group, bool is_day) {
                for (std::size_t i=0;i<vec.size();++i) {
                    auto& c=vec[i];
                    auto m=c.values();
                    group.add(c,m);
                    if (is_day) {
                        daily.push_back(m[5]);
                        paired.push_back(m[9]);
                    }
                    tables.groups << prefix << (is_day ? ",day," : ",fund,") << ids[i] << ',' << c.full << ','
                                  << c.ready << ',' << c.answers << ',' << c.outputs << ',' << c.scored << ','
                                  << c.native.n << ',' << c.diagnostic.n;
                    for (int z : {5,8,9,7,10,11,13,14}) tables.groups << ',' << m[z];
                    tables.groups << '\n';
                }
            };
            add(day,s.dates,dates,true);
            add(fund,s.codes,codes,false);
            for (const auto& [kind, eq] : std::array{std::pair{"pool",&pooled},std::pair{"day",&dates},
                                                      std::pair{"fund",&codes}}) {
                auto& t=tables.summary;
                t << prefix << ',' << kind;
                pool.print(t);
                t << ',' << dates.total << ',' << dates.total-dates.answered << ',' << dates.total-dates.has_output
                  << ',' << dates.total-dates.scored << ',' << codes.total << ',' << codes.total-codes.answered
                  << ',' << codes.total-codes.scored << ',' << eq->total << ',' << eq->nonempty << ','
                  << eq->scored << ',' << eq->native << ',' << eq->diagnostic << ',' << eq->tail();
                report(t,eq->compute());
                t << '\n';
            }
            if (p != Method::carry)
                compare(frame+",anchor_same,"+method_names[k]+",same_rows", b, tables, paired);
        }
        // If the two policies choose different subsets, these comparisons
        // describe conditional means. Chain views use all scorable units.
        for (auto [base, trial] : std::array{
            std::pair{0,1},std::pair{2,1},std::pair{2,0},std::pair{0,4},std::pair{0,5},std::pair{0,6},
            std::pair{3,1},std::pair{3,0},std::pair{3,2}}) {
            if (base>=n_methods || trial>=n_methods) continue;
            if (view==View::own && base==3) continue; // relevant comparison is same rows above
            V diffs;
            for (int i=0;i<b.n;++i) diffs.push_back(by_day.at(Method(base))[i] - by_day.at(Method(trial))[i]);
            compare(frame+','+method_names[base]+','+method_names[trial]+
                    (view==View::own ? ",own_sets" : ",matched_chain"), b, tables, diffs);
        }
    }
}
int main(int argc, char** argv) try {
    check(argc==3, "nav_measure DIRECTORY NEW_RESULT_DIRECTORY");
    const fs::path root=argv[1], dest=argv[2];
    check(fs::is_regular_file(root/"locked-decisions.json") &&
          fs::is_regular_file(root/"labels.json"), "lock before scoring");
    check(dest.parent_path()==root && fs::create_directory(dest), "new result directory required");
    Tables tables(dest);
    for (char tag : std::string("HESD")) {
        std::map<std::string,Rows> rows;
        load_sample(root,tag,rows);
        for (const auto& [w,r] : rows) {
            for (int scope=0;scope<2;++scope) study(r,w,scope,root,tables);
            std::cout << w << " done\n" << std::flush;
        }
    }
    tables.close();
    return 0;
} catch (const std::exception& e) {
    std::cerr << "ERROR " << e.what() << '\n'; return 1;
}
