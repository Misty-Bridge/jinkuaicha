#include "study.hpp"
#include <cmath>
#include <stdexcept>

namespace delayed {
namespace {
void check(bool good,const char *message) {
    if(!good) throw std::invalid_argument(message);
}
void observe(Totals& y,Outcome x) {
    ++y.n;
    if(x==Outcome::correct) ++y.c;
    else if(x==Outcome::wrong) ++y.m;
    else check(x==Outcome::unknown,"nonfinal tag");
}
}
bool proposes(Policy p,int sign,double score) {
    check(sign>=-1 && sign<=1 && std::isfinite(score) && score>=0 &&
        (p==Policy::z || score<=1),"invalid score");
    return sign && (p==Policy::z ? score>2 : score<=.05);
}
void order(Day& day,Policy p) {
    for(auto& x:day.proposals) check(proposes(p,x.sign,x.score),"not an admissible proposal");
    std::sort(day.proposals.begin(),day.proposals.end(),[=](const Item& a,const Item& b){
        return a.score==b.score?a.code<b.code:(p==Policy::z?a.score>b.score:a.score<b.score);
    });
}
Trace simulate(const std::vector<Day>& days,Parameters spec,const Lookup& find) {
    Ledger ledger(spec);
    Trace t;
    for(auto& day:days) {
        Request r{ledger.completed()+1,day.date,{},{}};
        // Label lookup is restricted to already accepted items due today.
        for(auto k:ledger.due()) r.receipts.push_back({k.first,k.second,find(k)});
        for(auto& x:day.proposals) r.ranked.push_back(x.code);
        t.steps.push_back(ledger.publish(std::move(r)));
    }
    t.at_close=ledger.answers();
    t.journal=ledger.journal();
    t.seal=ledger.seal();
    const auto copy=Ledger::restore(spec,t.journal,t.seal);
    check(ledger.totals()==copy.totals() && ledger.answers()==copy.answers(),"checkpoint replay");
    // Decisions for the whole calendar are frozen. Completion never feeds back
    // into the ledger, including for decisions too near the end to be due.
    Totals prefix{};
    for(auto& [k,seen]:t.at_close) {
        const auto final=find(k);
        check(seen==Outcome::wait || final==seen,"outcome changed");
        t.after_settlement.emplace(k,final);
        observe(t.final,final);
        observe(prefix,seen==Outcome::wait?Outcome::unknown:seen);
    }
    check(prefix==ledger.totals(),"terminal accounting");
    return t;
}
Profile requirement(const std::vector<Day>& days,const Trace& full,Rate rate) {
    check(days.size()==full.steps.size() && !days.empty(),"calendar");
    Profile h;
    Count n=0,post=0;
    for(std::size_t j=0;j<days.size();++j) {
        const auto& d=days[j];
        const auto& step=full.steps[j];
        check(step.taken==Count(d.proposals.size()),"not the full path");
        for(auto& x:d.proposals) {
            ++n;
            post+=full.after_settlement.at({int(j+1),x.code})==Outcome::correct;
        }
        const Count before=step.prior.c;
        check(before<=post && step.after.n==n,"full prefix");
        const auto A=n-rate.credit(post), B=rate.credit(post)-rate.credit(before);
        const Count need=rate.required(n,before);
        check(need==std::max<Count>(0,A+B) && B>=0,"decomposition");
        h.rows.push_back({d.date,n,before,post,A,B,need});
        if(need>h.initial) {h.initial=need;h.tight=j;}
        if(A>h.minimum_post) {h.minimum_post=A;h.hindsight=j;}
        if(B>h.max_gap) {h.max_gap=B;h.lag=j;}
    }
    check(h.initial>=h.minimum_post && h.initial-h.minimum_post<=h.max_gap,"delay cost");
    return h;
}
PairBounds contrast(const Trace& a,const Trace& b,Rate rate) {
    PairBounds out;
    const auto& left=a.after_settlement;
    const auto& right=b.after_settlement;
    for(auto& [key,value]:left) {
        const auto it=right.find(key);
        if(it!=right.end()) {
            check(value==it->second,"incompatible common labels");
            ++out.both;
            out.unknown_common+=value==Outcome::unknown;
        } else out.exclusive_a+=value==Outcome::unknown;
    }
    for(auto& [key,value]:right)
        if(!left.contains(key)) out.exclusive_b+=value==Outcome::unknown;
    out.known_error_delta=a.final.m-b.final.m;
    const Count ref=rate.excess(a.final.m,a.final.n)-rate.excess(b.final.m,b.final.n);
    out.lo_units=ref-rate.q*out.exclusive_b;
    out.hi_units=ref+rate.q*out.exclusive_a;
    if(a.final.n && b.final.n) {
        const long double wa=1.L/a.final.n,wb=1.L/b.final.n;
        const long double correct=a.final.c*wa-b.final.c*wb;
        const long double joint=(wa-wb)*out.unknown_common;
        out.accuracy_lo=correct-wb*out.exclusive_b+std::min(0.L,joint);
        out.accuracy_hi=correct+wa*out.exclusive_a+std::max(0.L,joint);
    }
    return out;
}
} // namespace delayed
