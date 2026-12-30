#include "index.hpp"
#include <cassert>
#include <fstream>
#include <iostream>
#include <sstream>
using namespace idx;
using namespace std;
int main(int argc,char**argv){
 if(argc==1){
 assert(utc("2026-07-01","16:00","America/New_York")==utc("2026-07-02","04:00","Asia/Shanghai"));
 assert(utc("2026-12-01","16:00","America/New_York")==utc("2026-12-02","05:00","Asia/Shanghai"));
 struct Asset{long at;double price;string digest;};
 map<string,Asset> a{{"sh000300",{3,123,"test"}}};
 auto check=[](auto,long t,long d){return t<=d;};
 assert(live_cn(a,"sh000300",{true,1,5},3,4,check));
 assert(!live_cn(a,"sh000300",{true,1,5},5,4,check));
 assert(!live_cn(a,"sh000300",{true,1,5},2,4,check));
 V x(127),y(127);for(int i=0;i<127;i++){x[i]=i*.001;y[i]=-x[i];}
 Panel p{{"a",x},{"b",x},{"c",y},{"d",x}};
 p["b"][126]=NAN;
 Groups g{{"a","1"},{"b","1"},{"c","1"},{"d","2"}};
 auto r=idx::select(p,g,0,126);
 assert(!r.at("b").keep&&r.at("c").keep&&r.at("d").keep&&r.at("b").cluster=="a");
 assert(!idx::select(p,g,1,127).contains("b"));
 assert(classify({true,2,4},4,Quote{4,5,10},true)==State::pending);
 assert(classify({false,2,4},4,{},true)==State::closed);
 assert(classify({true,2,4},5,Quote{4,5,10},true)==State::ok);
 assert(cny(100,7,8)==87.5);return 0;}
 if(argc!=3)return 2;
 Panel p;Groups g;string l,k,f;ifstream c("catalog.csv"),a("returns.csv");
 getline(c,l);while(getline(c,l)){istringstream s(l);getline(s,k,',');getline(s,g[k],',');}
 vector<string> cols;getline(a,l);istringstream h(l);getline(h,k,',');while(getline(h,k,','))cols.push_back(k);
 size_t n=0;
 while(getline(a,l)){istringstream s(l);getline(s,k,',');if(k>argv[1])break;
 for(auto&i:cols){string v;getline(s,v,',');p[i].push_back(v.empty()?NAN:stod(v));}n++;}
 auto w=stoul(argv[2]);if(n<w)return 3;
 cout<<"id,cluster,duplicate,keep\n";
 for(auto&[i,m]:idx::select(p,g,n-w,n))cout<<i<<","<<m.cluster<<","<<m.duplicate<<","<<m.keep<<"\n";
}
