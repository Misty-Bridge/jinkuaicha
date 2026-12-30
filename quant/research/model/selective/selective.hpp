#pragma once

#include <algorithm>
#include <charconv>
#include <chrono>
#include <utility>
#include <tuple>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// V3. Arithmetic on an already eligible, frozen, point-in-time population.
// Prediction, history and selective output are separate. Never label a missing
// observation as zero, or construct future calibration only from accepted rows.
namespace ml08::selective {
namespace detail {
inline constexpr double missing=std::numeric_limits<double>::quiet_NaN();
using Time=std::int64_t;
inline bool positive(double x){return x>0&&std::isfinite(x);}
inline bool nonnegative(double x){return x>=0&&std::isfinite(x);}
inline bool clock(Time t) {
    if(t<10000101000000LL||t>99991231235959LL)return false;
    int d=int(t/1000000);
    using namespace std::chrono;
    return year_month_day{year(d/10000),month(unsigned(d/100%100)),day(unsigned(d%100))}.ok()
        &&t%100<60&&t/100%100<60&&t/10000%100<24;
}
inline double nearest(std::vector<double> x,int percentile,bool signed_scores=false){
    if(x.size()<60)return missing;
    if(x.size()>126)x.erase(x.begin(),x.end()-126);
    for(double v:x)if(!std::isfinite(v)||(!signed_scores&&v<0))return missing;
    size_t j=(x.size()*percentile+99)/100-1;
    std::nth_element(x.begin(),x.begin()+j,x.end());
    return x[j];
}
// Positive vendor decimals, no locale, no exponent. Comparison is exact even
// when the two prices map to the same double. Do not accept truncated tokens.
inline std::string normalized(const std::string& s){
    if(s.empty()||s.size()>128||s.front()=='.'||s.back()=='.')throw std::invalid_argument("decimal");
    size_t point=s.size();
    for(size_t j=0;j<s.size();j++){
        if(s[j]=='.'&&point==s.size())point=j;
        else if(s[j]<'0'||s[j]>'9')throw std::invalid_argument("decimal");
    }
    size_t i=0,last=s.size();
    while(i+1<point&&s[i]=='0')++i;
    while(last>point+1&&s[last-1]=='0')--last;
    if(last==point+1)--last;
    auto r=s.substr(i,last-i);
    if(r=="0")throw std::invalid_argument("zero price");
    return r;
}
inline int compare(const std::string&a,const std::string&b){
    auto n=a.find('.'),m=b.find('.');
    if(n==std::string::npos)n=a.size();
    if(m==std::string::npos)m=b.size();
    return n!=m?(n>m?1:-1):int(a>b)-int(a<b);
}
inline long double decimal(const std::string& s){
    long double x=0;
    auto [p,ec]=std::from_chars(s.data(),s.data()+s.size(),x,std::chars_format::fixed);
    if(ec!=std::errc{}||p!=s.data()+s.size()||!(x>0&&std::isfinite(x)))
        throw std::invalid_argument("decimal range");
    return x;
}
inline double distance(long double higher,long double lower){
    return static_cast<double>(10000.L*std::log1p((higher-lower)/lower));
}
struct Width {
    bool ok=false;
    double plus=missing,minus=missing;
};
inline Width width(long double point,double lo,double hi){
    const double rounded=static_cast<double>(point);
    if(!(positive(rounded)&&positive(lo)&&positive(hi)&&lo<=rounded&&rounded<=hi))return {};
    double p=hi==rounded?0:distance(hi,point),m=lo==rounded?0:distance(point,lo);
    if(!nonnegative(p)||!nonnegative(m))return {};
    return {true,p,m};
}
} // namespace detail

inline int sign_decimal(const std::string& price,const std::string& nav){
    return detail::compare(detail::normalized(price),detail::normalized(nav));
}
inline double quantile(std::vector<double> chronological_absolute_bp){
    return detail::nearest(std::move(chronological_absolute_bp),90);
}
inline double median(std::vector<double> chronological_R){
    return detail::nearest(std::move(chronological_R),50);
}
struct Error {std::int64_t decision,visible;double absolute_bp;std::string version={};};
struct Sample {std::int64_t decision,visible;double absolute_bp,anchor_bp;std::string version={};};
struct Risk {std::int64_t decision,known;double R;};
struct Calibration {
    std::string status="history_short";
    int n=0;
    double q=detail::missing;
};
struct PairCalibration {
    std::string status="history_short";
    int n=0;
    double q=detail::missing,qH=detail::missing;
};
// Same fund and same decision clock only. The caller has verified each label.
// A delayed day enters when unlocked. Corrections never replace the first label.
namespace detail {
inline bool slot(int hhmmss){
    return hhmmss==150500||hhmmss==103000||hhmmss==113000||hhmmss==143000;
}
template<class Event>
std::string ordered(std::vector<Event>& events,Time asof,int hhmmss) {
    if(!clock(asof)||!slot(hhmmss))return "bad_clock";
    std::erase_if(events,[asof](const Event&e){return e.visible>asof||e.decision>=asof;});
    for(auto& e:events)
        if(!clock(e.decision)||!clock(e.visible)||e.decision%1000000!=hhmmss||
           e.visible<=e.decision)return "bad_clock";
    auto key=[](const Event& e){return std::tie(e.visible,e.decision,e.version);};
    std::sort(events.begin(),events.end(),[&](auto&a,auto&b){return key(a)<key(b);});
    std::set<Time> used;
    size_t n=0;
    for(size_t i=0;i<events.size();++i){
        if(i+1<events.size()&&key(events[i])==key(events[i+1]))return "duplicate";
        if(!used.insert(events[i].decision).second)continue;
        if(i!=n)events[n]=std::move(events[i]);
        ++n;
    }
    events.resize(n);
    if(n>126)events.erase(events.begin(),events.end()-126);
    return "ok";
}
}
inline PairCalibration calibrate_pair(std::vector<Sample> events,std::int64_t asof,int hhmmss=150500){
    auto status=detail::ordered(events,asof,hhmmss);
    if(status!="ok")return {status};
    std::vector<double> v,h;
    for(auto& e:events){
        if(!detail::nonnegative(e.absolute_bp)||!detail::nonnegative(e.anchor_bp))return {"bad_error"};
        v.push_back(e.absolute_bp);
        h.push_back(e.anchor_bp);
    }
    int n=int(v.size());
    if(n<60)return {"history_short",n};
    return {"ok",n,quantile(std::move(v)),quantile(std::move(h))};
}
inline Calibration calibrate(std::vector<Error> errors,std::int64_t asof,int hhmmss=150500){
    std::vector<Sample> pair;
    pair.reserve(errors.size());
    for(auto& e:errors)pair.push_back({e.decision,e.visible,e.absolute_bp,0,e.version});
    auto c=calibrate_pair(std::move(pair),asof,hhmmss);
    return {c.status,c.n,c.q};
}
struct Residual {
    std::int64_t decision,visible;
    double actual_over_cls_bp,absolute_anchor_bp;
    std::string version={};
};
struct History {
    std::string status="history_short";
    int n=0;
    double q=detail::missing,qH=detail::missing,mean_absolute=detail::missing;
    double p05=detail::missing,p95=detail::missing;
};
// Signed residuals are 10000*log(N/cls), so multiply the new CLS point
// by exp(p05/10000) and exp(p95/10000). This is NOT a coverage guarantee.
inline History calibrate_log(std::vector<Residual> events,std::int64_t asof,int hhmmss=150500){
    auto status=detail::ordered(events,asof,hhmmss);
    if(status!="ok")return {status};
    std::vector<double> absolute,h,s;
    for(auto&e:events){
        if(!std::isfinite(e.actual_over_cls_bp)||!detail::nonnegative(e.absolute_anchor_bp))
            return {"bad_error"};
        s.push_back(e.actual_over_cls_bp);
        absolute.push_back(std::abs(e.actual_over_cls_bp));
        h.push_back(e.absolute_anchor_bp);
    }
    int n=int(s.size());
    if(n<60)return {"history_short",n};
    double mean=static_cast<double>(std::accumulate(absolute.begin(),absolute.end(),0.L)/n);
    return {"ok",n,quantile(absolute),quantile(h),mean,detail::nearest(s,5,true),detail::nearest(s,95,true)};
}
inline double prior_median(const std::vector<Risk>& events,std::int64_t decision,int hhmmss=150500){
    if(!detail::slot(hhmmss)||!detail::clock(decision)||decision%1000000!=hhmmss)return detail::missing;
    std::vector<std::pair<std::int64_t,double>> good;
    for(auto&e:events){
        if(e.decision>=decision||e.known>decision)continue;
        if(!detail::clock(e.decision)||!detail::clock(e.known)||e.known<e.decision||
           e.decision%1000000!=hhmmss||!detail::nonnegative(e.R))return detail::missing;
        good.emplace_back(e.decision,e.R);
    }
    std::sort(good.begin(),good.end());
    std::vector<double> v;
    std::int64_t prior=0;
    for(auto [t,x]:good){
        if(t==prior)return detail::missing;
        prior=t;
        v.push_back(x);
    }
    return median(std::move(v));
}

struct NetDecision {
    std::string status="invalid_bounds";
    double plus=detail::missing,minus=detail::missing,R=detail::missing;
    bool answer=false;
};
inline NetDecision nav_score(double cls,double lo,double hi,double q,double qH,double median_R){
    NetDecision z;
    auto width=detail::width(cls,lo,hi);
    if(!width.ok)return z;
    z.plus=width.plus;z.minus=width.minus;
    if(!detail::nonnegative(q)){z.status="history_short";return z;}
    z.R=q+std::max(z.plus,z.minus);
    if(!std::isfinite(z.R)){z.status="invalid_risk";z.R=detail::missing;return z;}
    if(!detail::nonnegative(qH)||!detail::nonnegative(median_R))z.status="history_short";
    else if(!(z.R<qH))z.status="anchor_limit";
    else if(z.R>median_R)z.status="median_limit";
    else {z.answer=true;z.status="ok";}
    return z;
}

struct Score {
    std::string status="invalid_bounds";
    int sign=0;
    double m=detail::missing,q=detail::missing,B=detail::missing,s0=detail::missing,s1=detail::missing;
    bool base=false,answer=false;
};
namespace detail {
inline Score decide(long double cls,double lo,double hi,long double price,double q,int direction){
    Score z;
    auto width=detail::width(cls,lo,hi);
    if(!width.ok)return z;
    if(!(price>0&&std::isfinite(price))){z.status="invalid_price";return z;}
    if(!nonnegative(q)){z.status="history_short";return z;}
    z.sign=direction;
    z.m=distance(std::max(price,cls),std::min(price,cls));
    if(direction>0&&static_cast<double>(price)==hi)z.m=width.plus;
    if(direction<0&&static_cast<double>(price)==lo)z.m=width.minus;
    z.q=q;
    z.B=direction>0?width.plus:direction<0?width.minus:std::max(width.plus,width.minus);
    z.s0=z.m-q;
    z.s1=z.s0-z.B;
    if(!std::isfinite(z.s1)){z.status="invalid_score";return z;}
    z.base=direction!=0&&z.s0>0;
    z.answer=direction!=0&&z.s1>0;
    z.status="ok";
    return z;
}
}
inline Score score(double cls,double lo,double hi,double price,double q){
    return detail::decide(cls,lo,hi,price,q,int(price>cls)-int(price<cls));
}
inline Score score(const std::string& cls,double lo,double hi,const std::string& price,double q){
    try {
        auto p=detail::normalized(price),v=detail::normalized(cls);
        return detail::decide(detail::decimal(v),lo,hi,detail::decimal(p),q,detail::compare(p,v));
    }catch(const std::invalid_argument&){return {"invalid_decimal"};}
}
inline std::vector<bool> top(const std::vector<std::string>& codes,const std::vector<double>& scores,int percent=80){
    if(codes.size()!=scores.size()||
       (percent!=10&&percent!=25&&percent!=50&&percent!=65&&percent!=80&&percent!=90&&percent!=100))
        throw std::invalid_argument("invalid quota");
    std::set<std::string> unique;
    for(size_t i=0;i<codes.size();i++){
        auto& code=codes[i];
        if(code.size()!=6||code.find_first_not_of("0123456789")!=std::string::npos||
           !unique.insert(code).second||!std::isfinite(scores[i]))
            throw std::invalid_argument("invalid cohort");
    }
    std::vector<bool> keep(codes.size(),false);
    if(codes.size()<5)return keep;
    std::vector<size_t> ids(codes.size());
    std::iota(ids.begin(),ids.end(),0);
    std::sort(ids.begin(),ids.end(),[&](auto a,auto b){
        return scores[a]==scores[b]?codes[a]<codes[b]:scores[a]>scores[b];
    });
    for(size_t j=0;j<codes.size()*percent/100;++j)keep[ids[j]]=true;
    return keep;
}
} // namespace ml08::selective
