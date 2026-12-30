#include "adaptive.hpp"
#include <chrono>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
using namespace ml08;
using ml08::selective::AdaptiveCuts;
static void guard(bool ok,const char* m){if(!ok)throw std::runtime_error(m);}
static void near(double x,double y,double t=2e-14){guard(std::abs(x-y)<=t,"difference");}
static Prediction fake(const Week& w,const V&a){
    const auto [l,h]=std::minmax_element(a.begin(),a.end());
    Prediction q{"approx"};
    q.cls=q.inner_lo=q.inner_hi=1.+std::inner_product(w.cls.w.begin(),w.cls.w.end(),a.begin(),0.);
    q.lo=1.+(*l-1e-12);q.hi=1.+(*h+1e-12);return q;
}
static Week data(V w,std::vector<V> v){
    Week t;t.cls.w=std::move(w);t.inner={t.cls.w};t.outer=std::move(v);return t;
}
static auto verify(const Week&w,const V&a){
    auto q=fake(w,a);
    auto b=selective::adaptive(w,a,1,0,1,q);
    guard(b.status=="ok","invalid");
    guard(b.pool_lo<=b.lo&&b.lo<=b.joint_lo&&b.joint_lo<=q.inner_lo&&
          b.pool_hi>=b.hi&&b.hi>=b.joint_hi&&b.joint_hi>=q.inner_hi,"nesting");
    return b;
}
int main()try{
    V a{.02,-.01};
    auto w=data({.5,.5},{{.49,-.51},{-.51,.49},{0,0},{-1,-1}});
    auto r=verify(w,a);
    near(r.lo_return,.0047);near(r.hi_return,.0053);
    auto reverse=verify(w,{-.02,.01});
    near(reverse.hi_return,-.0047);near(reverse.lo_return,-.0053);
    auto constant=verify(w,{.001,.001});
    near(constant.hi_return,.001);near(constant.lo_return,.001);
    auto p=verify(data({1.},{}),{.003});
    near(p.hi_return,.003);near(p.lo_return,.003);
    for(double k:{1.e-290,1.e-20,1.,1.e80,1.e300}){
        auto s=w;
        for(auto& row:s.outer)for(double&z:row)z*=k;
        auto t=verify(s,a);
        near(t.hi_return,r.hi_return);near(t.lo_return,r.lo_return);
    }
    guard(AdaptiveCuts(data({.5,.5},{{NAN,1}}))(a,1,0,1,fake(w,a)).status=="bad_cut","NaN");
    guard(AdaptiveCuts(data({.5,.5},{{1,1}}))(a,1,0,1,fake(w,a)).status=="empty_cut","positive");
    guard(AdaptiveCuts(w)(a,2,0,1,fake(w,a)).status=="point_mismatch","point");
    guard(AdaptiveCuts(w)({.5},1,0,1,fake(w,a)).status=="bad_input","size");
    guard(AdaptiveCuts(w)(a,0,0,1,fake(w,a)).status=="bad_input","anchor");
    guard(AdaptiveCuts(w)(a,1,0,0,fake(w,a)).status=="bad_input","split");
    auto m=w; m.outer={{1.,-1.e-303},{-1.,1.e-303}};
    m.cls.w={1.e-303,1.};m.inner={m.cls.w};
    auto deg=verify(m,a);
    near(deg.hi_return,-.01);near(deg.lo_return,-.01);
    auto nc=verify(w,{.01,std::nextafter(.01,.02)});
    guard(nc.hi_return>=nc.lo_return,"near constant");
    std::mt19937_64 gen(20261230);std::uniform_real_distribution<double> noise(-.015,.015);
    double err=0,scale_error=0;
    for(int p:{2,8,12,100}){
        V u(p,1./p);
        for(int trial=0;trial<500;++trial){
            V x(p);for(auto& z:x)z=noise(gen);
            std::vector<V> plane(64,V(p));
            for(auto&v:plane){
                for(auto&z:v)z=noise(gen);
                const double average=std::accumulate(v.begin(),v.end(),0.)/p;
                for(double&z:v)z-=average+1.e-5;
            }
            auto model=data(u,plane);
            auto b=verify(model,x);
            auto y=x;
            for(double&z:y)z=z*10.+.03;
            auto q=verify(model,y);
            auto s=verify(model,V(x.rbegin(),x.rend()));
            for(auto&v:plane)std::reverse(v.begin(),v.end());
            auto perm=verify(data(u,plane),V(x.rbegin(),x.rend()));
            const double e=std::max(std::abs(q.lo_return-10*b.lo_return-.03),
                                    std::abs(q.hi_return-10*b.hi_return-.03));
            scale_error=std::max(scale_error,e);
            err=std::max({err,std::abs(perm.lo_return-b.lo_return),std::abs(perm.hi_return-b.hi_return)});
            guard(s.status=="ok","reversed directions");
        }
    }
    guard(err<2e-14&&scale_error<2e-14,"invariance");
    std::cout<<std::setprecision(17)<<"random=2000 max_permutation="<<err<<" max_scale_shift="<<scale_error<<'\n';
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}
