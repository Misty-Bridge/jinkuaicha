#pragma once
// V3 supplemental box identification. No training code or access to prices.
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace ml08::sharp {
struct Row {
    int code;                 // six decimal digits in the transport
    double lower,upper;
    bool base;
    int sign;                 // -1,0,+1. A predicted tie is never a strict answer.
    int loss;                 // -1 unknown; 0 correct; 1 error (ties count as error)
};
struct Range {int low=0,high=0;};
inline bool operator==(Range x,Range y){return x.low==y.low&&x.high==y.high;}
struct Bounds {
    int pivots=0;
    int must_answer=0,may_answer=0,missing=0,missing_parity=0;
    std::vector<unsigned char> forced,possible,at_lower;
    Range shared_base,shared_lower,shared_must,shared_may,candidate_errors;
    Range difference,parity_difference,at_lower_difference;
};
namespace detail {
inline void require(bool ok,const char* reason){if(!ok)throw std::invalid_argument(reason);}
inline bool higher(double a,int ca,double b,int cb){return a==b?ca<cb:a>b;}
inline Range count(int forced,int free_one,int free,int slots){
    return {forced+std::max(0,slots-(free-free_one)),forced+std::min(free_one,slots)};
}
inline void include(Range& dst,Range src,bool first){
    if(first)dst=src;
    else dst={std::min(dst.low,src.low),std::max(dst.high,src.high)};
}
enum Attribute {Base,Lower,Must,May,KnownWrong,CanBeWrong,ForMin,ForMax,ParityMin,ParityMax,N};
using Marks=std::array<int,N>;
inline void plus(Marks& total,const Marks& v){
    for(int j=0;j<N;++j)total[j]+=v[j];
}
}

inline Bounds evaluate(const std::vector<Row>& rows,int k) {
    using namespace detail;
    require(rows.size()<=10000,"too many rows");
    int n=static_cast<int>(rows.size());
    require(k>=0&&k<=n,"quota");
    Bounds z;
    z.forced.assign(n,k>0);
    z.possible.assign(n,0);
    z.at_lower.assign(n,0);
    int n0=0;
    std::vector<int> order(n);std::iota(order.begin(),order.end(),0);
    for(const auto& a:rows){
        require(a.code>=0&&a.code<=999999,"code");
        require(std::isfinite(a.lower)&&std::isfinite(a.upper)&&a.lower<=a.upper,"interval");
        require(a.loss>=-1&&a.loss<=1&&a.sign>=-1&&a.sign<=1,"label");
        require(a.sign!=0||(a.loss!=0&&a.upper<=0),"parity");
        n0+=a.base;z.missing+=a.loss<0;z.missing_parity+=a.loss<0&&a.sign==0;
        z.must_answer+=a.lower>0;z.may_answer+=a.upper>0;
    }
    require(n0==k,"baseline quota");
    std::sort(order.begin(),order.end(),[&](int i,int j){return rows[i].code<rows[j].code;});
    for(int i=1;i<n;++i)require(rows[order[i]].code!=rows[order[i-1]].code,"duplicate code");
    if(!k)return z;
    std::sort(order.begin(),order.end(),[&](int i,int j){
        return higher(rows[i].lower,rows[i].code,rows[j].lower,rows[j].code);
    });
    for(int i=0;i<k;++i)z.at_lower[order[i]]=1;
    std::vector<Marks> flags(n);
    Marks base{},lower{};
    for(int j=0;j<n;++j){
        const auto& a=rows[j];
        const int at_min=a.loss==-1?!a.base:a.loss;
        const int at_max=a.loss==-1?a.base:a.loss;
        flags[j]={a.base,z.at_lower[j],a.lower>0,a.upper>0,a.loss==1,a.loss!=0,
                  at_min,at_max,a.sign==0?1:at_min,a.sign==0?1:at_max};
        if(a.base)plus(base,flags[j]);
        if(z.at_lower[j])plus(lower,flags[j]);
    }
    z.at_lower_difference={base[ForMin]-lower[ForMin],base[ForMax]-lower[ForMax]};
    std::array<Range,N> extrema{};
    std::vector<signed char> kind(n);
    for(int i=0;i<n;++i){
        // Among selected upper keys i ranks last. Any lower key ahead of
        // that cutoff must be selected. The remaining slots are exchangeable.
        const auto& pivot=rows[i];
        int fixed=0,free=0;
        Marks need{},pool{};
        for(int j=0;j<n;++j){
            const auto& a=rows[j];
            if(i==j||higher(a.lower,a.code,pivot.upper,pivot.code)){
                kind[j]=1;++fixed;plus(need,flags[j]);
            }else if(higher(a.upper,a.code,pivot.upper,pivot.code)){
                kind[j]=0;++free;plus(pool,flags[j]);
            }else kind[j]=-1;
        }
        int slots=k-fixed;
        if(slots<0||slots>free)continue;
        for(int j=0;j<n;++j){
            z.forced[j]&=(kind[j]==1||(kind[j]==0&&slots==free));
            z.possible[j]|=(kind[j]==1||(kind[j]==0&&slots>0));
        }
        for(int h=0;h<N;++h)
            include(extrema[h],count(need[h],pool[h],free,slots),z.pivots==0);
        ++z.pivots;
    }
    require(z.pivots>0,"no feasible top-k selection");
    z.shared_base=extrema[Base];z.shared_lower=extrema[Lower];
    z.shared_must=extrema[Must];z.shared_may=extrema[May];
    z.candidate_errors={extrema[KnownWrong].low,extrema[CanBeWrong].high};
    z.difference={base[ForMin]-extrema[ForMin].high,base[ForMax]-extrema[ForMax].low};
    z.parity_difference={base[ParityMin]-extrema[ParityMin].high,
                         base[ParityMax]-extrema[ParityMax].low};
    require(z.shared_lower.high==k&&z.difference.low<=z.at_lower_difference.low&&
            z.difference.high>=z.at_lower_difference.high&&
            z.parity_difference.low>=z.difference.low&&z.parity_difference.high<=z.difference.high,
            "inconsistent envelope");
    return z;
}
}
