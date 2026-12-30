// Build against unmodified confseq @ c08c6a66f77fbb2797c4d54e8b226fe8c42a5b67 (MIT).
#include <cassert>
#include <cmath>
#include <array>
#include <iomanip>
#include <iostream>
#include <limits>
#include <uniform_boundaries.h>

int main(){
    constexpr double alpha=.05/12;
    // confseq parameterises its tuning by v_opt, not by rho. Invert its linear map.
    using Mix=confseq::TwoSidedNormalMixture;
    const double v_opt=1./Mix::best_rho(1.,alpha);
    if(std::abs(Mix::best_rho(v_opt,alpha)-1.)>1.e-14)return 1;
    Mix ref(v_opt,alpha);
    const double logthreshold=std::log(1/alpha);
    std::array<long double,6> cumulative{};
    long double low=0,high=0,cap=0;
    long long prev=-1,seq,k,m,e0,e1,h0,h1;
    int n=0;
    std::cout<<std::setprecision(18);
    while(std::cin>>seq>>k>>m>>e0>>e1>>h0>>h1){
        if(seq<=prev||k<=0||m<0||m>k||e0<0||e1<0||h0<0||h1<0||e0+h0>m||e1+h1>m)return 2;
        prev=seq;
        auto val=[k](long long x){return static_cast<long double>(x)/k;};
        long double d=val(m);
        cumulative[seq%6]+=d*d;
        low+=val(e0-e1-h1);
        high+=val(e0-e1+h0);
        cap+=d;
        ++n;
        long double radius=0;
        for(double v:cumulative)if(v>0){
            double x=ref.bound(v,logthreshold);
            if(std::abs(ref.log_superMG(x,v)-logthreshold)>1.e-11)return 3;
            radius+=x;
        }
        std::cout<<seq<<' '<<n<<' '<<cumulative[seq%6]<<' '<<radius<<' '
                 <<std::max(-cap,low-radius)/n<<' '<<std::min(cap,high+radius)/n<<'\n';
    }
    return !std::cin.eof()||!std::cout;
}
