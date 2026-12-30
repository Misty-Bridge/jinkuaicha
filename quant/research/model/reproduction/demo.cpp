// Standalone, deterministic demonstration. The integer times below are
// synthetic logical ticks, not market calendar or disclosure evidence.
#include "model.hpp"
#include "selective/selective.hpp"
#include <cmath>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>

int main() {
    auto require=[](bool b) { if (!b) throw std::runtime_error("demo invariant"); };
    std::vector<ml08::Row> sample;
    for (int i=0;i<252;++i) {
        const double r0=(i*41%127-63)*.0002, r1=(i*57%109-54)*.00023;
        const double noise=(i*3%11-5)*.00001;
        sample.push_back({2*i+1, 2*i+2, .6*r0+.4*r1+noise, {r0,r1}});
    }
    const auto fit=ml08::train("synthetic.A+B", sample, 505, 519);
    require(fit.cls.status=="ok" && fit.cls.w.size()==2);
    const auto p=ml08::predict(fit,507,{.01,-.005},1.0);
    require(p.status=="approx" && p.lo<=p.cls && p.cls<=p.hi);
    // A valid internal estimate alone never authorizes publication.
    const auto gate=ml08::selective::nav_score(p.cls,p.lo,p.hi,ml08::NA,ml08::NA,ml08::NA);
    require(gate.status=="history_short" && !gate.answer);
    require(ml08::predict(fit,519,{.01,-.005},1.0).status=="anchor");
    std::cout<<std::setprecision(17)
             <<"synthetic_version "<<fit.version<<"\n"
             <<"training_rows "<<fit.n<<"\n"
             <<"synthetic_weights "<<fit.cls.w[0]<<" "<<fit.cls.w[1]<<"\n"
             <<"internal_estimate "<<p.cls<<"\n"
             <<"near_optimal_envelope "<<p.lo<<" "<<p.hi<<"\n"
             <<"publication "<<gate.status<<"\n";
}
