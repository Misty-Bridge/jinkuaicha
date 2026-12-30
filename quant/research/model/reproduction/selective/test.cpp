#include "selective.hpp"
#include <iostream>
#include <numeric>
#include <random>

using namespace ml08::selective;
namespace {
int checks=0;
void check(bool good,const std::string& what){
    ++checks;
    if(!good)throw std::logic_error(what);
}
template<class F> void must_throw(F f,const char* what){
    bool thrown=false;
    try{f();}catch(const std::invalid_argument&){thrown=true;}
    check(thrown,what);
}
std::int64_t date(int shift){
    using namespace std::chrono;
    year_month_day d{sys_days(year(2020)/January/1)+days(shift)};
    return (std::int64_t(int(d.year()))*10000+unsigned(d.month())*100+unsigned(d.day()))*1000000+150500;
}
void calibration_tests(){
    std::vector<Error> e;
    std::vector<Sample> a;
    std::vector<Risk> r;
    for(int i=0;i<130;i++){
        e.push_back({date(i),date(i)+1,double(i+1)});
        a.push_back({date(i),date(i)+1,double(i+1),double(2*i+2)});
        r.push_back({date(i),date(i),double(i+1)});
    }
    auto c=calibrate(e,date(59));
    check(c.n==59&&c.status=="history_short"&&std::isnan(c.q),"59");
    c=calibrate(e,date(60));
    check(c.n==60&&c.q==54,"60");
    check(calibrate(e,date(60)+1).q==55,"visible at release");
    check(calibrate(e,date(126)).q==114,"126");
    check(calibrate(e,date(130)).q==118,"truncated");
    check(prior_median(r,date(60))==30&&prior_median(r,date(130))==67,"lower median");
    check(std::isnan(prior_median(r,date(59))),"prior short");
    std::reverse(a.begin(),a.end());
    auto z=calibrate_pair(a,date(130));
    check(z.n==126&&z.q==118&&z.qH==236,"same cohort");
    a.front().visible=date(132);
    a.front().absolute_bp=INFINITY;
    z=calibrate_pair(a,date(130));
    check(z.n==126&&z.q==117&&z.qH==234,"delayed");
    check(calibrate_pair(a,date(133)).status=="bad_error","invalid");
    auto delayed=e;
    delayed[0].visible=date(129)+2;delayed[0].absolute_bp=900;
    check(calibrate(delayed,date(130)).q==119,"visible order, not economics");
    delayed.push_back({date(0),date(129)+3,0,"correction"});
    check(calibrate(delayed,date(130)).q==119,"later correction ignored");
    delayed.push_back({date(0),date(129)+2,0,"zzz"});
    check(calibrate(delayed,date(130)).q==119,"version order");
    std::vector<Residual> signed_e;
    for(int i=0;i<60;i++)signed_e.push_back({date(i),date(i)+1,double(i-30),1.5});
    auto hist=calibrate_log(signed_e,date(60));
    check(hist.q==27&&hist.p05==-28&&hist.p95==26&&hist.qH==1.5&&hist.mean_absolute==15,"signed");
    check(calibrate_log(signed_e,date(60),103000).status=="bad_clock","mixed slots");
    e.push_back(e.back());
    check(calibrate(e,date(130)).status=="duplicate","duplicate forecast");
    e.pop_back();e[1].visible=e[1].decision;
    check(calibrate(e,date(130)).status=="bad_clock","in-sample");
    check(calibrate(e,20250230180000).status=="bad_clock","calendar");
    r.push_back(r.back());
    check(std::isnan(prior_median(r,date(130))),"duplicate R");
}
void decision_tests(){
    check(sign_decimal("001.000","1")==0,"canonical");
    check(sign_decimal("1.000000000000000000000000001","1")>0,"exact");
    check(sign_decimal("0.0999","0.10")<0,"decimal order");
    for(std::string s:{"0","-1","1e-2","01.0.",".1"," 1","1a","nan",""}){
        must_throw([&](){sign_decimal(s,"1");},"decimal refuse");
        check(!score("1",.9,1.1,s,0).answer,"invalid price");
    }
    auto p=score("1.000",.98,1.04,"1.0000",0);
    check(p.status=="ok"&&p.sign==0&&!p.answer&&p.B>390&&p.B<393,"parity");
    check(!score("1.1",1.1,1.2,"1.2",0).answer,"upper equality");
    check(!score("1.2",1.1,1.2,"1.1",0).answer,"lower equality");
    auto u=score(1,.98,1.04,1.06,10);
    auto d=score(1,.98,1.04,.96,10);
    check(u.sign==1&&d.sign==-1&&u.answer&&d.answer&&u.B>d.B,"one sided");
    check(!score(1,.98,1.04,1.06,u.m-u.B).answer,"equality after residual");
    check(!score(1,.98,1.04,1.04,0).answer,"strict");
    check(!score(1,.98,1.04,0,0).answer,"no price");
    check(!score(1,1.01,1.04,1.5,0).answer,"point excluded");
    check(!score(1,.9,1.01,2,-1).answer,"negative q");
    check(!score(1,.9,1.01,2,INFINITY).answer,"inf q");
    check(score(1,.9,1.01,1.009,0).base&&!score(1,.9,1.01,1.009,0).answer,"base only");
    auto n=nav_score(1,.98,1.04,10,500,500);
    check(n.answer&&n.R==u.B+10,"price blind");
    check(!nav_score(1,.98,1.04,10,n.R,500).answer,"anchor tie");
    check(nav_score(1,.98,1.04,10,500,n.R).answer,"median tie");
    check(!nav_score(1,.98,1.04,10,500,n.R-.01).answer,"high R");
    auto early=nav_score(1,.98,1.04,10,500,NAN);
    check(!early.answer&&early.R==n.R&&early.status=="history_short","R during warmup");
    check(u.answer&&!nav_score(1,.98,1.04,10,1,1).answer,"direction only");
    check(n.answer&&!score(1,.98,1.04,NAN,10).answer,"NAV only");
}
void quota_tests(){
    std::vector<std::string> codes={"900004","900003","900002","900001","900005"};
    std::vector<double> scores(5,-3.);
    auto mask=top(codes,scores);
    check(mask==std::vector<bool>({true,true,true,true,false}),"ties");
    for(int q:{10,25,50,65,80,90,100}){
        auto m=top(codes,scores,q);
        check(std::count(m.begin(),m.end(),true)==5*q/100,"quotas");
    }
    must_throw([&](){top(codes,scores,95);},"grid");
    scores.back()=NAN;
    must_throw([&](){top(codes,scores);},"invalid cohort");
    scores.pop_back();codes.pop_back();
    check(top(codes,scores)==std::vector<bool>(4,false),"small");
    codes[1]=codes[0];must_throw([&](){top(codes,scores);},"duplicate");
}
void property_tests(){
    std::mt19937 gen(20261230);
    std::uniform_real_distribution<double> level(.05,15),frac(1.e-5,.07),q(0,500);
    for(int i=0;i<20000;i++){
        double cls=level(gen),lo=cls*(1-frac(gen)),hi=cls*(1+frac(gen));
        double price=cls*(1+(i%2?1:-1)*frac(gen)),risk=q(gen);
        auto z=score(cls,lo,hi,price,risk);
        auto criterion=price>hi*std::exp(risk/1.e4)||price<lo*std::exp(-risk/1.e4);
        check(z.status=="ok"&&z.answer==criterion,"interval identity");
        check(z.s1<=z.s0&&(!z.answer||z.base),"monotone");
        check(z.answer||!score(cls,lo*.99,hi*1.01,price,risk+1).answer,"wider cannot accept");
    }
}
}
int main()try{
    calibration_tests();decision_tests();quota_tests();property_tests();
    std::cout<<checks<<" synthetic assertions passed\n";
    return 0;
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}
