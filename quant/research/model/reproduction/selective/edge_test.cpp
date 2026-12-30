#include "selective.hpp"
#include "adaptive.hpp"
#include <iostream>
#include <iomanip>
#include <random>
#include <stdexcept>
namespace {
using namespace ml08;
namespace s=ml08::selective;
void check(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
s::AdaptiveResult cut(const V& plane,const V& a,const V& w){
    Week q;q.cls.w=w;q.inner={w};q.outer={plane};
    Prediction p{"approx"};
    p.lo=.98;p.hi=1.03;
    p.cls=p.inner_lo=p.inner_hi=1+std::inner_product(w.begin(),w.end(),a.begin(),0.);
    auto z=s::adaptive(q,a,1,0,1,p);
    check(z.status=="ok","adaptive status");return z;
}
}
int main()try {
    using namespace ml08;
    // One constraint 2w0-w1-w2<=0. Splitting the last coordinate
    // does not change the feasible return set, but changes the projection.
    auto a=cut({2,-1,-1},{.02,.01,-.01},{0,1,0});
    auto b=cut({2,-1,-1,-1},{.02,.01,-.01,-.01},{0,1,0,0});
    const double correct=.04/3.;
    check(std::abs(a.hi_return-.05/3.)<1.e-16&&std::abs(b.hi_return-.16/9.)<1.e-16&&
          a.hi_return>correct&&b.hi_return>a.hi_return,"duplicate columns");
    // Opposite sides are not interchangeable. The wrong side reverses answers.
    auto up=s::score("1",.95,1.0001,"1.001",2.);
    auto down=s::score("1",.9999,1.05,"0.999",2.);
    check(up.answer&&down.answer,"correct adverse side");
    check(up.s0-10000*std::log(1./.95)<0&&down.s0-10000*std::log(1.05)<0,"wrong adverse side");
    check(!s::score("1",.9999,1.05,"1.001",2.).answer&&
          !s::score("1",.95,1.0001,"0.999",2.).answer,"flipped label");
    // Direct binary64 parsing can differ from long double then binary64.
    // This affects the artificial zero-width probe, not the original string.
    auto inspect=[](const std::string& cls){
        double raw=0;
        auto end=cls.data()+cls.size();
        auto [p,ec]=std::from_chars(cls.data(),end,raw,std::chars_format::fixed);
        check(p==end&&ec==std::errc{},"decimal");
        double consistent=static_cast<double>(s::detail::decimal(s::detail::normalized(cls)));
        auto old=s::score(cls,raw,raw,"10",5);
        auto base=s::score(cls,consistent,consistent,"10",5);
        auto real=s::score(cls,raw*.99,raw*1.01,"10",5);
        check(base.status=="ok"&&base.B==0&&real.status=="ok"&&base.s0==real.s0,"probe");
        check((old.status=="ok")==bool(raw==consistent),"roundoff classification");
        if(old.status=="ok")check(old.s0==base.s0,"base unchanged");
        return raw!=consistent;
    };
    // Just above 1 + 2^-53 in decimal.
    bool issue=inspect("1.00000000000000011103");
    std::mt19937_64 g(20261230);
    int mismatch=0;
    for(int j=0;j<100000;++j){
        std::string v=std::to_string(1+g()%7)+"."+std::to_string(100000000000000ULL+g()%900000000000000ULL);
        mismatch+=inspect(v);
    }
    std::cout<<std::setprecision(17)<<"duplication="<<a.hi_return<<','<<b.hi_return
        <<" exact="<<correct<<" probe_example="<<issue<<" probe_mismatches="<<mismatch<<"/100000\n";
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}
