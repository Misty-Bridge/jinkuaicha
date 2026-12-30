#pragma once
#include <algorithm>
#include <cmath>
#include <map>
#include <vector>
#include <string>
#include <stdexcept>
#include <optional>
namespace idx {
using V=std::vector<double>;
inline double corr(const V&a,const V&b){
 if(a.size()!=b.size()||a.empty())throw std::invalid_argument("size");
 double x=0,y=0;
 for(size_t j=0;j<a.size();j++){x+=a[j];y+=b[j];}
 x/=a.size();y/=a.size();double xx=0,yy=0,xy=0;
 for(size_t j=0;j<a.size();j++){
 auto u=a[j]-x,v=b[j]-y;xx+=u*u;yy+=v*v;xy+=u*v;}
 return xx*yy>0?xy/std::sqrt(xx*yy):0;
}
struct Member{std::string cluster,duplicate;bool keep=false;};
using Panel=std::map<std::string,V>;
using Groups=std::map<std::string,std::string>;
inline auto select(const Panel&p,const Groups&g,size_t begin,size_t end,size_t cap=100){
 if(end<=begin||end-begin<126)throw std::invalid_argument("window");
 std::map<std::string,Member> out;Panel train;
 for(auto&[k,a]:p){
 if(end>a.size())throw std::invalid_argument("truncated");
 V v(a.begin()+begin,a.begin()+end);
 if(std::all_of(v.begin(),v.end(),[](double x){return std::isfinite(x)&&x>-1;})&&corr(v,v)>.99){
 train.emplace(k,v);out[k]={k,k};}
 }
 std::map<std::string,double> peak;
 for(auto&[k,a]:train){
 peak[k]=0;
 for(auto&[j,b]:train){
 if(j>=k)break;
 if(g.at(k)!=g.at(j))continue;
 auto r=corr(a,b);
 if(r>=.90){
 auto l=out[k].cluster,h=out[j].cluster;if(l<h)std::swap(l,h);
 if(l!=h)for(auto&[_,m]:out)if(m.cluster==l)m.cluster=h;
 }
 if(r>=.995&&out[j].duplicate==j&&out[k].duplicate==k)out[k].duplicate=j;
 }}
 // Maximise distance from already selected same-family representatives.
 while(cap--){
 std::string best;
 for(auto&[k,m]:out)if(!m.keep&&m.duplicate==k&&(best.empty()||peak[k]<peak[best]))best=k;
 if(best.empty())break;
 out[best].keep=true;
 for(auto&[k,a]:train)if(g.at(k)==g.at(best))peak[k]=std::max(peak[k],corr(a,train.at(best)));
 }
 return out;
}
enum class State{closed,not_open,pending,missing,ok};
struct Session{bool trading;long open,close;};
struct Quote{long timestamp,received;double level;};
inline State classify(Session s,long t,std::optional<Quote> q,bool final){
 if(!s.trading)return State::closed;
 if(t<s.open)return State::not_open;
 if(final&&t<s.close)return State::pending;
 if(!q)return State::missing;
 if(q->received>t)return State::pending;
 if(q->timestamp<(final?s.close:s.open)||q->timestamp>s.close||q->timestamp>q->received||!std::isfinite(q->level)||q->level<=0)return State::missing;
 return State::ok;
}
inline double cny(double local,double cny_per_usd,double unit_per_usd){
 double r=local*cny_per_usd/unit_per_usd;
 if(!(local>0&&cny_per_usd>0&&unit_per_usd>0&&r>0&&std::isfinite(r)))throw std::invalid_argument("fx");
 return r;
}
}
#include "zones.hpp"
namespace idx {
// Inject jkc::ingest::AssetSet and current_asset. Use raw levels rather
// than provider-rounded percentages. Only explicitly requested CN IDs.
template<class Assets,class Validate>
inline std::optional<Quote> live_cn(const Assets& assets,const std::string& id,
 Session session,long received,long decision,Validate current){
 if(id.size()!=8||!(id.starts_with("sh000")||id.starts_with("sz399"))||
 id.find_first_not_of("0123456789",2)!=std::string::npos)return {};
 auto it=assets.find(id);if(it==assets.end())return {};
 auto& a=it->second;
 if(a.digest.empty()||!current(id,a.at,decision))return {};
 Quote q{a.at,received,a.price};
 if(classify(session,decision,q,false)!=State::ok)return {};
 return q;
}
}
