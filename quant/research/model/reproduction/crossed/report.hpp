#pragma once
#include "cross.hpp"
namespace crossed {
inline constexpr std::array policies{
    "z1_roster","z1_original","z0_common","z1_common","z0_common5","z1_common5","w0","w1",
    "s1_given_original","anchor_refuse","anchor_plus","anchor_minus"
};
using Rates=std::array<Rate,policies.size()>;
struct Flow {
    I full{},eligible{},original{},no_pair{},no_pair_ans{},v1_tie{},v0_tie{},both_tie{},tie_ans{};
    I common{},common_answers{},small{},small_ans{},matched{},matched_answers{},events{},missing{};
    void add(const Record& x,const Chosen& m) {
        ++full;
        eligible+=x.eligible; original+=x.original;
        if (!x.eligible) return;
        if (!x.paired) { ++no_pair; no_pair_ans+=x.original; return; }
        v1_tie+=!x.s1; v0_tie+=!x.s0; both_tie+=!x.s0&&!x.s1;
        tie_ans+=x.original && !x.s0;
        if (!x.common()) return;
        ++common; common_answers+=x.original;
        if (!m.match) { ++small; small_ans+=x.original; return; }
        ++matched; matched_answers+=m.w1; events+=x.state=="unit"; missing+=x.state=="missing";
    }
    void check_counts() const {
        check(eligible-no_pair-v1_tie-v0_tie+both_tie==common && common-small==matched &&
              original-no_pair_ans-tie_ans==common_answers && common_answers-small_ans==matched_answers,
              "funnel accounting");
    }
    static void title(std::ostream& t) {
        t << ",full,eligible,original,no_pair,no_pair_ans,v1_tie,v0_tie,both_tie,v0_tie_ans,"
             "common,common_answers,small,small_ans,matched,matched_answers,matched_unit,matched_missing";
    }
    void emit(std::ostream& t) const {
        check_counts();
        for (auto v : {full,eligible,original,no_pair,no_pair_ans,v1_tie,v0_tie,both_tie,tie_ans,common,
                       common_answers,small,small_ans,matched,matched_answers,events,missing}) t << ',' << v;
    }
};
struct Calc {
    Flow flow;
    Grid grid;
    Rates rates;
    void apply(const Record& x,int scope,bool reversed=false) {
        auto m=x.chosen[scope];
        if (reversed) m.w0=m.alternate;
        flow.add(x,m);
        grid.add(x.s0,x.s1,m,x.y);
        auto apply=[&](int i,int s,bool yes) { rates[i].add(s,yes,x.y); };
        apply(0,x.s1,x.original);
        if (x.eligible) apply(1,x.s1,x.original);
        if (x.common()) {
            const bool z0=(reversed?x.z0_alt:x.z0)>2;
            apply(2,x.s0,z0);
            apply(3,x.s1,x.z1>2);
            if (m.match) {
                apply(4,x.s0,z0);
                apply(5,x.s1,x.z1>2);
                apply(6,x.s0,m.w0);
                apply(7,x.s1,m.w1);
            }
        }
        if (x.original) {
            apply(8,x.s1,true);
            apply(9,x.s0,x.paired && x.s0);
            apply(10,x.s0?x.s0:1,x.paired);
            apply(11,x.s0?x.s0:-1,x.paired);
        }
    }
};
inline void grid_header(std::ostream& t) {
    t << ",k,both,swaps,unknown_union,unknown0,unknown1,flip,flip_both,flip0,flip1,"
         "true_flat0,true_flat1,reciprocal_changes";
    for (auto name : names) t << ',' << name << "_observed," << name << "_low," << name << "_high";
}
inline void grid_values(std::ostream& t,const Grid& g) {
    auto u=g.observed();
    for (auto k : {g.quota,g.both,g.switches,g.unknown,g.unknown0,g.unknown1,g.flip,g.flip_both,
                   g.flip0,g.flip1,g.ties0,g.ties1,g.changed_by_reciprocal}) t << ',' << k;
    for (std::size_t j=0;j<names.size();++j) {
        const auto lo=ratio(50.*g.lower[j],g.quota), hi=ratio(50.*g.upper[j],g.quota);
        check(!g.quota || lo<=hi,"interval order");
        t << ',' << u[j] << ',' << lo << ',' << hi;
    }
}
inline void rate_header(std::ostream& t) {
    t << ",policy,opportunities,answers,unknown,correct,wrong,actual_flat,positive,positive_correct,"
         "positive_unknown,coverage_pct,known_acc_pct,errors_low_per100,errors_high_per100,acc_low_pct,acc_high_pct";
}
struct Tables {
    std::ofstream flow, daily, rates, daily_rates, cells, effects, coefficients, reason;
    Tables(const fs::path& dest):
        flow(output(dest/"funnel.csv")), daily(output(dest/"daily.csv")),
        rates(output(dest/"policies.csv")), daily_rates(output(dest/"daily-policies.csv")),
        cells(output(dest/"cells.csv")), effects(output(dest/"contrasts.csv")),
        coefficients(output(dest/"contributions.csv")), reason(output(dest/"qualification.csv")) {
        const std::string key="window,scope,board";
        flow << key; Flow::title(flow); grid_header(flow);
        flow << ",calendar,below_five,zero_quota,valid_dates,common_known_dates\n";
        daily << key << ",date"; Flow::title(daily); grid_header(daily); daily << '\n';
        rates << key; rate_header(rates); rates << ",calendar,no_opportunity_days,no_answer_days,unknown_only_days\n";
        daily_rates << key << ",date"; rate_header(daily_rates); daily_rates << '\n';
        cells << key << ",cell,k,correct,wrong,unknown,truth_flat,known_pct,low_pct,high_pct\n";
        effects << key << ",effect,quantity,pooled,calendar,effective_dates,draws,day_mean,block_low,block_high,"
                   "under250,num2_known,num2_low,num2_high\n";
        coefficients << "window,scope,date,code,s0,s1,w0,w1,y,twice_u_if_minus,twice_v_if_minus,"
                        "twice_u_if_zero,twice_v_if_zero,twice_u_if_plus,twice_v_if_plus\n";
        reason << key << ",status,quote,n\n";
    }
    void close() {
        flow.close(); daily.close(); rates.close(); daily_rates.close(); cells.close();
        effects.close(); coefficients.close(); reason.close();
    }
};
inline void write_cells(Tables& tab,const std::string& prefix,const Grid& g) {
    for (int j=0;j<4;++j) {
        const I correct=g.known[j]/2;
        const I u=j<2?g.unknown0:g.unknown1;
        const I parity=j<2?g.ties0:g.ties1;
        const I k=g.quota;
        check(2*correct==g.known[j] && g.lower[j]==g.known[j] && g.upper[j]==g.known[j]+2*u,
              "cell bounds");
        tab.cells << prefix << ',' << names[j] << ',' << k << ',' << correct << ',' << k-u-correct << ','
                  << u << ',' << parity << ',' << ratio(100.*correct,k-u) << ','
                  << ratio(100.*correct,k) << ',' << ratio(100.*(correct+u),k) << '\n';
    }
}
inline void write_coef(std::ostream& t,const std::string& name,const Record& x,int scope) {
    const auto& m=x.chosen[scope];
    if (!m.w0 && !m.w1) return;
    t << name << ',' << x.date << ',' << std::setfill('0') << std::setw(6) << x.code << ',' << x.s0
      << ',' << x.s1 << ',' << m.w0 << ',' << m.w1 << ',' << x.y;
    for (int y=-1;y<=1;++y) {
        auto c=contribution(x.s0,x.s1,m.w0,m.w1,y);
        t << ',' << c[4] << ',' << c[5];
    }
    t << '\n';
}
inline void summarize(Tables& t,const std::string& prefix,const Calc& total,
                      const std::map<int,Calc>& dated,const Blocks& boot) {
    const auto& g=total.grid;
    I small=0, zero=0, common=0;
    std::array<I,policies.size()> nop{},noa{},unknown{};
    std::array<Vector<V>,3> values;
    for (auto& [date,part] : dated) {
        auto& b=part.grid;
        small+=part.flow.matched==0;
        zero+=!b.quota;
        common+=b.quota>b.unknown0 && b.quota>b.unknown1;
        t.daily << prefix << ',' << date;
        part.flow.emit(t.daily); grid_values(t.daily,b); t.daily << '\n';
        const auto result=b.observed();
        for (std::size_t j=0;j<names.size();++j) {
            values[0][j].push_back(result[j]);
            values[1][j].push_back(ratio(50.*b.lower[j],b.quota));
            values[2][j].push_back(ratio(50.*b.upper[j],b.quota));
        }
        for (std::size_t i=0;i<policies.size();++i) {
            auto& r=part.rates[i];
            nop[i]+=!r.pool; noa[i]+=!r.n; unknown[i]+=r.n && r.n==r.unknown;
            t.daily_rates << prefix << ',' << date << ',' << policies[i];
            r.report(t.daily_rates); t.daily_rates << '\n';
        }
    }
    t.flow << prefix;
    total.flow.emit(t.flow); grid_values(t.flow,g);
    t.flow << ',' << dated.size() << ',' << small << ',' << zero << ',' << dated.size()-zero << ',' << common << '\n';
    write_cells(t,prefix,g);
    for (std::size_t j=0;j<policies.size();++j) {
        t.rates << prefix << ',' << policies[j];
        total.rates[j].report(t.rates);
        t.rates << ',' << dated.size() << ',' << nop[j] << ',' << noa[j] << ',' << unknown[j] << '\n';
    }
    constexpr std::array labels{"observed","lower","upper"};
    const auto obs=g.observed();
    for (std::size_t j=0;j<names.size();++j) for (int k=0;k<3;++k) {
        auto ci=boot.estimate(values[k][j]);
        double pooled=k==0?obs[j]:ratio(50.*(k==1?g.lower[j]:g.upper[j]),g.quota);
        t.effects << prefix << ',' << names[j] << ',' << labels[k] << ',' << pooled << ',' << dated.size()
                  << ',' << ci.days << ',' << ci.draws << ',' << ci.point << ',' << ci.low << ',' << ci.high
                  << ',' << (ci.days<250) << ',' << g.known[j] << ',' << g.lower[j] << ',' << g.upper[j] << '\n';
    }
}
} // namespace crossed
