#include "stats.hpp"

using namespace navtrial;
using namespace std::chrono;
Clock when(int index, int hhmmss=150500) {
    year_month_day d(sys_days(2024y/January/1) + days(index));
    return (Clock(int(d.year())) * 10000 + unsigned(d.month()) * 100 + unsigned(d.day())) * 1000000 + hhmmss;
}
template<class T> void throws(T run) {
    try { run(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("did not reject invalid argument");
}
Frozen input(int i) {
    return {when(i),when(i-1,180000),when(i+6,180000),when(i,80000),"version",1.,.98,true,true,true,true,true};
}
Pair news(int i) {
    return {when(i),when(i+1,80000),1.,.98,1.,"v1",Evidence::verified};
}
void boundary() {
    check(!passes(2,2,4) && !passes(1,2,.9) && passes(1,2,1) && passes(0,1,0), "threshold");
    check(!passes(missing,1,1) && !passes(0,1,missing) && !passes(0,-1,1), "bad input");
    Rolling r;
    throws([&]{r.before(20240230150500LL);});
    throws([&]{r.reveal(news(0),when(0));});
    throws([&]{r.reveal(Pair{},when(0));});
    throws([&]{r.close_day(when(1),true);});
    auto duplicate=news(0);
    duplicate.visible=when(1);
    check(r.reveal(duplicate,when(1)), "at decision");
    duplicate.version="amended";
    duplicate.realized=.5;
    check(!r.reveal(duplicate,when(1)), "do not amend");
    auto s=r.before(when(1));
    check(s.n==1 && s.previous==0 && std::isnan(s.avg), "no fake zeros");
    r.close_day(when(1),true);
    throws([&]{r.close_day(when(1),true);});
    throws([&]{r.reveal(duplicate,when(1));});
    for (int i=2;i<=210;++i) {
        check(r.reveal(news(i-1),when(i)), "new pair");
        auto h=r.before(when(i));
        check(h.n==std::min(i,126) && h.previous==std::clamp(i-60,0,126), "window");
        if (i>=60) check(h.avg==0 && h.carry>0 && h.q==0 && h.qh>0, "paired scales");
        auto reply=point_only(input(i),r);
        check((reply.action==Answer::Action::estimate)==(i>=120), "double warmup");
        if (i<120) check(std::isnan(reply.value), "hidden point");
    }
    auto old=news(0);
    old.visible=when(211);
    check(!r.reveal(old,when(211)), "duplicate after rolling eviction");
    for (int i=211;i<220;++i) {
        auto x=input(i);
        switch (i) {
            case 211: x.clock_verified=false; break;
            case 212: x.units_verified=false; break;
            case 213: x.not_stale=false; break;
            case 214: x.trading_anchor=false; break;
            case 215: x.until=x.asof; break;
            case 216: x.release=x.asof+1; break;
            case 217: x.anchor_known=x.asof+1; break;
            case 218: x.model_version.clear(); break;
            default: x.accepted_model=false;
        }
        auto z=point_only(x,r);
        check(z.action!=Answer::Action::estimate && std::isnan(z.value) && std::isnan(z.lower) &&
              std::isnan(z.upper), "fail closed");
    }
    Rolling unverified(Evidence::scenario);
    throws([&]{unverified.reveal(news(0),when(1));});
    check(point_only(input(1),unverified).status=="unverified_history", "proxy separation");
    Rolling late;
    auto earlier=news(1), recent=news(2);
    earlier.visible=when(5);
    check(late.reveal(recent,when(4)), "earlier disclosure");
    check(late.reveal(earlier,when(5)), "late economic day");
    auto state=late.before(when(5));
    check(state.first==when(2) && state.last==when(1), "actual reveal order");
}
void matched() {
    Decision a,b,c;
    a.code=3; b.code=2; c.code=1;
    for (auto x : {&a,&b,&c}) {
        x->s.q=1; x->risk=2; x->s.avg=3; x->ready=true; x->carry=true;
        x->point=1; x->realized=1; x->anchor=.9; x->state="ok"; x->s.low=0; x->s.high=0;
    }
    rank({&a,&b,&c},0);
    check(!c.masks[0].q, "zero answers");
    a.answer=b.answer=true;
    rank({&a,&b,&c},1);
    check(b.masks[1].avg && c.masks[1].risk && !a.masks[1].q, "code tiebreak");
    Cell chain,own;
    b.state="unit";
    for (auto x : {&a,&b,&c}) {
        for (auto view : {View::chain,View::own}) {
            auto z=assess(*x,Method::original,1,view);
            (view==View::chain?chain:own).add(*x,z,Method::original);
        }
    }
    check(chain.answers==2 && chain.fallback==1 && chain.scored==2 &&
          chain.native.n==1 && chain.unit==1 && chain.native.hit==1, "unit and fallback");
    check(own.scored==1 && own.outputs==2 && own.native.n==1 &&
          own.values()[5]==0 && chain.values()[5]>0, "denominator");
    check(std::isnan(Cell{}.values()[5]), "empty group");
    check(quantile({0.,10.},.95)==9.5, "linear quantile");
}
int main() {
    boundary(); matched();
    std::cout << "PASS clocks, pairing, duplicate, reveal order, refusal, threshold, rank and accounting\n";
}
