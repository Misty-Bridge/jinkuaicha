// A data-free C++20 smoke test for a clean release of the core library.
#include "model.hpp"
#include "nav_policy/point_policy.hpp"
#include <cmath>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <vector>
using namespace ml08;
namespace {
void check(bool b,const char* reason) { if (!b) throw std::runtime_error(reason); }
std::vector<Row> series(int n) {
    std::vector<Row> obs;
    for (int i=0;i<n;++i) {
        V x;
        for (int k=0;k<12;++k)
            x.push_back((((i+11)*(k*k*13+317)+k*7+i*i)%911-455)*.00001);
        const double y=.63*x[0]+.27*x[3]+.10*x[5]+((i%3)-1)*.000001;
        obs.push_back({1000+2*i,1001+2*i,y,x});
    }
    return obs;
}
}
int main() {
    auto obs=series(252);
    const auto first=train("ordered.synthetic.12",obs,1600,1700);
    check(first.cls.status=="ok" && first.cls.w.size()==12 && first.outer.size()==64 &&
          !first.inner.empty() && first.version.size()==64,"training");
    check(std::abs(std::accumulate(first.cls.w.begin(),first.cls.w.end(),0.)-1)<1e-8,"simplex");
    auto frozen=obs;
    frozen.back().visible=1601;
    auto visible=train(first.series,frozen,1600,1700);
    check(visible.n==251 && visible.version!=first.version,"availability");
    frozen.back().y=123;
    check(train(first.series,frozen,1600,1700).version==visible.version,"future label");
    auto change=obs;
    change[40].y+=.0001;
    check(train(first.series,change,1600,1700).version!=first.version,"data revision");
    auto alt=Config{};
    alt.pairs=16;
    check(train(first.series,obs,1600,1700,nullptr,alt).version!=first.version,"config revision");
    auto reversed=obs;
    for (auto& it:reversed) std::swap(it.x[0],it.x[1]);
    check(train("reordered.synthetic.12",reversed,1600,1700).version!=first.version,"ordered columns");
    const auto& a=obs[25].x;
    auto value=predict(first,1600,a,1.);
    auto side=batch_returns({first.cls,first.stable},a);
    check(value.status=="approx" && std::abs(1.+side[0]-value.cls)<1e-14 &&
          value.lo<=value.cls && value.cls<=value.hi,"same point and bound");
    auto action=predict(first,1600,a,1.,.02,2.);
    check(std::abs((value.cls-.02)*.5-action.cls)<1e-14,"adjustment");
    check(predict(first,1599,a,1.).status=="anchor" && predict(first,1700,a,1.).status=="anchor",
          "version boundary");
    check(predict(first,1600,V(11),1.).status=="anchor" && predict(first,1600,a,0.).status=="unavailable",
          "input domain");
    auto secondary=train(first.series,obs,1700,1800,&first);
    check(secondary.version!=first.version && secondary.cls.status=="ok","rolling week");
    auto short_window=train(first.series,series(125),1600,1700);
    check(short_window.cls.w.empty(),"short sample");
    nav_policy::Rolling r;
    auto reject=nav_policy::point_only(
        {20270104150500,20270104000000,20270111000000,20270101100000,first.version,
         value.cls,1.,true,true,true,false,true},r);
    check(reject.action==nav_policy::Answer::Action::no_point && std::isnan(reject.value),
          "unverified point");
    std::cout<<"PASS synthetic CLS, version binding, embargo, action, boundary and independent point policy\n";
}
