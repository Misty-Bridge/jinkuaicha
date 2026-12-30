#include "model.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <numeric>
#include <sstream>
#include <iomanip>
using namespace std;
using namespace chrono;
using namespace ml08;
using Fields=vector<string>;
Fields split(string s){
 if(!s.empty()&&s.back()=='\r')s.pop_back();
 istringstream in(s+",#");Fields r;
 for(string x;getline(in,x,',');)r.push_back(x);
 r.pop_back();return r;
}
long date(sys_days t){
 year_month_day d(t);return int(d.year())*10000+unsigned(d.month())*100+unsigned(d.day());
}
sys_days parse(string s){
 erase(s,'-');int v=stoi(s);
 year_month_day d{year(v/10000),month(v/100%100),day(v%100)};
 if(!d.ok())throw runtime_error("date");
 return sys_days(d);
}
string fmt(double x){
 if(!isfinite(x)||x<=0)return "NA";
 ostringstream s;s<<fixed<<setprecision(15)<<x;return s.str();
}
int main(int argc,char**argv){
 Config cfg;
 string mode=argc>1?argv[1]:"full";
 if(mode=="nogroup")cfg.group=false;
 else if(mode=="dense")cfg.sparse=false;
 else if(mode=="static")cfg.temporal=false;
 else if(mode!="full")return 2;
 ifstream a("nav.csv"),b("returns.csv");
 string s;getline(a,s);
 map<string,map<sys_days,Fields>> nav;
 while(getline(a,s)){
  auto r=split(s);if(r.size()!=10)throw runtime_error("nav");
  if(!nav[r[0]].emplace(parse(r[1]),r).second)throw runtime_error("duplicate");
 }
 getline(b,s);auto h=split(s);vector<size_t> idx;
 Fields pool={"sh000300","sh000016","sh000905","sh000852","sz399006","sh000928","sh000932","sh000933"};
 if(argc>3){pool.clear();ifstream file(argv[3]);for(string id;file>>id;)pool.push_back(id);if(pool.empty())return 4;}
 string series="scenario-pilot8-"+mode; if(argc>3)for(auto& id:pool)series+="-"+id;
 for(string k:pool)
  idx.push_back(find(h.begin(),h.end(),k)-h.begin());
 map<sys_days,V> xs;
 while(getline(b,s)){
  auto r=split(s);V x;
  for(auto i:idx)x.push_back(r.at(i).empty()?NA:stod(r.at(i)));
  if(!xs.emplace(parse(r[0]),x).second)throw runtime_error("duplicate");
 }
 if(xs.empty())return 2;
#ifdef CONTRAST
 ofstream detail("contrast.txt"); detail<<setprecision(17);
#endif
 ofstream pred("pred.txt"),labels("labels.txt"),log("versions.csv");
 log<<"code,release,version,n,cls,stable,lambda,alpha\n";
 if(argc<3)return 3; // Explicit research cohort required.
 vector<string> codes;
 map<string,string> board;
 if(argc>2){
  ifstream list(argv[2]);codes.clear();
  for(string id,type;list>>id>>type;){
   if((type!="LOF"&&type!="ETF")||board.contains(id))return 3;
   board[id]=type;codes.push_back(id);
  }
  if(codes.empty())return 3;
 }
 for(string c:codes){
  auto& f=nav[c];vector<Row> hist;Week w;sys_days prev{};
  for(auto& [d,x]:xs){
   long t=date(d),avail=date(d+days(1))*1000000+80000;
   auto sun=d-days(weekday(d).c_encoding());
   long rel=date(sun)*1000000+180000;
   auto it=f.find(d);bool exist=it!=f.end();
   bool anchor=f.contains(prev)&&exist&&prev+days(1)<=d&&next(f.find(prev))==it;
   if(t>=20250101&&t<20261228){
    if(w.release!=rel){
#ifdef CONTRAST
     auto prevw=w.until==rel&&w.stable.status=="ok"?w.stable.w:V{};
#endif
#ifdef CONTRAST
     Controls controls;
     auto plain=train(series+c,hist,rel,date(sun+days(7))*1000000+180000,&w,cfg);
     w=train_controls(controls,
#else
     w=train(
#endif
series+c,hist,rel,date(sun+days(7))*1000000+180000,&w,cfg);
#ifdef CONTRAST
     if(w.stable.status=="ok"){
      if(w.version!=plain.version||w.stable.w!=plain.stable.w||w.lambda!=plain.lambda||
         w.cls.w!=plain.cls.w||w.inner!=plain.inner||w.outer!=plain.outer)throw runtime_error("mismatch");
      for(size_t i=0;i<idx.size();i++)
       detail<<c<<' '<<rel<<' '<<i<<' '<<w.groups.at(i)<<' '<<w.lambda<<' '
             <<(find(controls.active.begin(),controls.active.end(),i)!=controls.active.end())<<' '
             <<(prevw.empty()?0:prevw[i])<<' '<<w.cls.w.at(i)<<' '<<w.stable.w.at(i)<<' '
             <<controls.no_time.w.at(i)<<' '<<controls.individual.w.at(i)<<' '<<controls.full.w.at(i)<<' '
             <<controls.fresh_only.w.at(i)<<' '<<w.version<<'\n';
     }
#endif
     log<<c<<','<<rel<<','<<w.version<<','<<w.n<<','<<w.cls.status<<','<<w.stable.status<<','<<w.lambda<<','<<w.alpha<<'\n';
    }
    double base=f.contains(prev)?stod(f.at(prev)[2]):NA;
    auto p=predict(w,t*1000000+150500,x,base);
    pred<<t<<' '<<c<<((board.contains(c)?board[c]=="LOF":c.starts_with("16"))?" LOF ":" ETF ")<<t<<"150000 "<<t<<"150500 "<<t<<"150500 "<<rel<<' '
        <<(w.version.empty()?"NA":w.version)<<' '<<date(prev)<<' '<<fmt(base)<<" NA "<<fmt(p.cls)<<' '<<fmt(p.lo)<<' '<<fmt(p.hi)<<" NA NA";
    for(auto fit:{&w.single,&w.equal,&w.ewls,&w.lasso})
     pred<<' '<<fmt(fit->w.size()==x.size()?base*(1+inner_product(x.begin(),x.end(),fit->w.begin(),0.)):NA);
    pred<<' '<<fmt(p.stable)<<'\n';
    if(anchor&&it->second[5]=="none")labels<<t<<' '<<c<<' '<<avail<<' '<<avail<<' '<<it->second[2]<<'\n';
   }
   double y=anchor&&!it->second[3].empty()?stod(it->second[3])/100:NA;
   hist.push_back({t*1000000+150000,avail,y,x});
   prev=d;
  }
 }
 return !(pred&&labels&&log);
}
