#pragma once
#include "../model.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <string>
#include <vector>

// Auxiliary scale sensitivity, never a replacement for the frozen classifier.
// Week::outer[j] = (g_j - b_j * 1)/(2*tilt_j), tilt_j>0.
// Positive rescaling of an entire stored row cancels after projecting.
namespace ml08::selective {
struct AdaptiveResult {
    std::string status;
    double lo=NA,hi=NA,joint_lo=NA,joint_hi=NA,pool_lo=NA,pool_hi=NA;
    double lo_return=NA,hi_return=NA; // unpadded coordinates for numerical checks
    std::size_t rows=0;
};
class AdaptiveCuts {
    struct Cut { V raw, centered; double norm; };
    std::vector<Cut> cuts_;
    V w_;
    std::string error_;
    static bool finite(const V& v) {
        return std::all_of(v.begin(),v.end(),[](double x){return std::isfinite(x);});
    }
    // Center after translation. Avoid subtracting an average of very large
    // levels, and keep constant coordinates exactly zero.
    static V center(const V& v){
        long double offset=0;
        for(double x:v)offset+=static_cast<long double>(x)-v[0];
        offset/=v.size();
        V c(v.size());
        for(std::size_t i=0;i<v.size();++i)
            c[i]=static_cast<double>((static_cast<long double>(v[i])-v[0])-offset);
        return c;
    }
public:
    explicit AdaptiveCuts(const Week& week):w_(week.cls.w){
        if(w_.empty()||!finite(w_)||week.inner.empty()){
            error_="bad_week";return;
        }
        cuts_.reserve(week.outer.size());
        for(const V& v:week.outer){
            if(v.size()!=w_.size()||!finite(v)){error_="bad_cut";return;}
            const auto [l,h]=std::minmax_element(v.begin(),v.end());
            if(*l>0){error_="empty_cut";return;}
            // Rows nonpositive on the whole simplex cannot tighten either side.
            if(*h<=0)continue;
            const double scale=std::max(-*l,*h);
            V u(v.size());
            for(std::size_t i=0;i<v.size();++i)u[i]=v[i]/scale;
            auto c=center(u);
            const double norm=std::inner_product(c.begin(),c.end(),c.begin(),0.);
            if(!(norm>0&&std::isfinite(norm))){error_="bad_norm";return;}
            cuts_.push_back({std::move(u),std::move(c),norm});
        }
    }
    [[nodiscard]] AdaptiveResult operator()(const V& a,double anchor,double dividend,
                                            double split,const Prediction& orig)const{
        if(!error_.empty())return {error_};
        if(a.size()!=w_.size()||!finite(a)||!(anchor>0&&split>0&&dividend>=0)
           ||!std::isfinite(anchor+dividend+split))return {"bad_input"};
        auto value=[&](double x){return (anchor*(1+x)-dividend)/split;};
        const auto [l,h]=std::minmax_element(a.begin(),a.end());
        if(orig.status!="approx"||!(orig.lo>0&&orig.lo<=orig.inner_lo&&
           orig.inner_lo<=orig.cls&&orig.cls<=orig.inner_hi&&orig.inner_hi<=orig.hi)
           ||!std::isfinite(orig.hi))return {"bad_base"};
        const double cls=value(std::inner_product(w_.begin(),w_.end(),a.begin(),0.));
        if(!(std::abs(cls-orig.cls)<=1e-12*std::max(1.,orig.cls)))return {"point_mismatch"};
        double lo=*l,hi=*h;
        const auto ac=center(a);
        if(!finite(ac))return {"center_overflow"};
        for(const auto& cut:cuts_){
            // dot(-a_c,g_c)=-dot(a_c,g_c). At most one of the two
            // multipliers is nonzero. The zero multiplier is the pool bound.
            const double c=std::inner_product(cut.centered.begin(),cut.centered.end(),
                                               ac.begin(),0.)/cut.norm;
            if(!std::isfinite(c))return {"projection_overflow"};
            if(c>0){
                double u=-std::numeric_limits<double>::infinity();
                for(std::size_t i=0;i<a.size();++i)u=std::max(u,a[i]-c*cut.raw[i]);
                hi=std::min(hi,u);
            }else if(c<0){
                double z=std::numeric_limits<double>::infinity();
                for(std::size_t i=0;i<a.size();++i)z=std::min(z,a[i]-c*cut.raw[i]);
                lo=std::max(lo,z);
            }
        }
        // Same absolute 1e-12 return-space padding as the original API.
        constexpr double pad=1e-12;
        const double L=value(lo-pad),H=value(hi+pad);
        const double pl=value(*l-pad),ph=value(*h+pad);
        if(!(L>0&&L<=orig.inner_lo&&H>=orig.inner_hi&&pl<=L&&H<=ph)
           ||!std::isfinite(pl)||!std::isfinite(ph))return {"invalid_envelope"};
        return {"ok",L,H,std::max(L,orig.lo),std::min(H,orig.hi),pl,ph,lo,hi,cuts_.size()};
    }
};
[[nodiscard]] inline AdaptiveResult adaptive(const Week& week,const V& a,double anchor,
                       double dividend,double split,const Prediction& orig){
    return AdaptiveCuts(week)(a,anchor,dividend,split,orig);
}
}
