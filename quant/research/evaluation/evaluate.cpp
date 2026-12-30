#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <vector>
#include <iomanip>
using namespace std;
using namespace chrono;
using Row=vector<string>;
void check(bool b){if(!b)throw runtime_error("invalid evidence");}
vector<Row> read(string name,size_t n){
 ifstream f(name);check(f.good());vector<Row> out;
 for(string line;getline(f,line);){
  istringstream ss(line);Row r;
  for(string x;ss>>x;)r.push_back(x);
  check(n==21?r.size()>=n:r.size()==n);out.push_back(r);
 }
 return out;
}
bool digits(string s,size_t n){return s.size()==n&&s.find_first_not_of("0123456789")==string::npos;}
sys_days parse_day(string s){
 check(digits(s,8));int v=stoi(s);
 year_month_day d{year(v/10000),month(v/100%100),chrono::day(v%100)};
 check(d.ok());return sys_days(d);
}
string datekey(sys_days t){
 auto d=year_month_day(t);
 return to_string(int(d.year())*10000+unsigned(d.month())*100+unsigned(d.day()));
}
bool clockok(string t){
 if(!digits(t,14))return false;
 parse_day(t.substr(0,8));int x=stoi(t.substr(8));
 return x/10000<24&&x/100%100<60&&x%100<60;
}
double num(string s){
 if(s=="NA")return NAN;
 size_t n;double x=stod(s,&n);check(n==s.size()&&isfinite(x));return x;
}
string decimal(string s){
 auto k=s.find('.');
 if(k==string::npos){k=s.size();s+=".";}
 string a=s.substr(0,k),b=s.substr(k+1);
 check(k&&k<=18&&b.size()<=24&&digits(a,k)&&digits(b,b.size()));
 return string(18-k,'0')+a+b+string(24-b.size(),'0');
}
int signof(string p,string v){auto a=decimal(p),b=decimal(v);return (a>b)-(a<b);}
double quant(vector<double> x,double p){
 sort(x.begin(),x.end());return x.at(ceil(x.size()*p)-1);
}
struct Pick{string code;double score[4];int error;};
int main(int argc,char** argv)try{
 check(argc==2);string mode=argv[1];check(mode=="synthetic"||mode=="scenario"||mode=="forward");
 // Receipt index is provided by an independent archive verifier, never inferred
 // from the prediction. No retrospective run can opt in by changing a flag.
 map<string,Row> receipts;
 if(mode=="forward"){
  for(auto r:read("receipts.txt",7)){
   check(digits(r[0],8)&&digits(r[1],6)&&clockok(r[3])&&clockok(r[4])&&clockok(r[5]));
   check(r[2].size()==64&&r[2].find_first_not_of("0123456789abcdef")==string::npos);
   check(r[6]=="verified"&&receipts.emplace(r[0]+r[1],r).second);
  }
  check(!receipts.empty());
 }
 map<string,Row> labels;
 for(auto r:read("labels.txt",5)){
  check(digits(r[0],8)&&digits(r[1],6)&&clockok(r[2])&&clockok(r[3])&&r[2]<=r[3]&&num(r[4])>0);
  check(labels.emplace(r[0]+r[1],r).second);
 }
 auto rows=read("pred.txt",21);sort(rows.begin(),rows.end());
 map<string,vector<pair<string,double>>> hist;
 map<string,string> versions;
 map<pair<string,string>,vector<Pick>> groups;
 ofstream out("audit.tsv"),sel("selection.tsv");
 out<<setprecision(16)<<"mode date code type status lag price anchor cls label q B lo hi single equal ewls lasso score strong placebo stable eligible\n";
 sel<<"date type code error base bound strong placebo\n";
 string last;
 for(auto r:rows){
  string d=r[0],c=r[1],g=r[2],key=d+c,cut=d+"150500";
  check(key!=last&&digits(c,6)&&(g=="ETF"||g=="LOF"));last=key;
  auto dt=parse_day(d);auto mon=dt-days(weekday(dt).iso_encoding()-1);
  string monday=datekey(mon)+"000000";
  bool pit=clockok(r[3])&&clockok(r[4])&&clockok(r[5])&&clockok(r[6])
   &&r[3]<=d+"150000"&&r[4]<=cut&&r[5]<=cut&&r[4]<=r[5]
   &&r[6]<monday&&r[6]>=datekey(mon-days(7))+"000000"&&r[7]!="NA";
  if(mode=="forward"){
   check(receipts.contains(key));
   auto& z=receipts.at(key);
   check(z[2]==r[7]&&z[3]<=r[6]&&z[4]>=r[5]&&z[4]<=cut&&z[5]>=z[4]&&z[5]<=cut);
   check(pit&&r[3]==d+"150000"&&r[3]<=r[4]);
  }
  if(pit){
   auto& v=versions[monday+c];if(v.empty())v=r[6]+":"+r[7];check(v==r[6]+":"+r[7]);
  }
  int lag=r[8]=="NA"?0:(dt-parse_day(r[8])).count();
  double p=num(r[10]),v=num(r[11]),l=num(r[12]),u=num(r[13]);
  auto it=labels.find(key);
  string y=it==labels.end()?"NA":it->second[4];
  bool blind=it==labels.end()||it->second[2]>cut;
  string status=!pit?"clock":!blind?"revealed":!(lag>0&&num(r[9])>0&&v>0)?"model":
   !(p>0)?"price":!(l>0&&l<=v&&v<=u)?"bound":"ok";
  vector<double> e,a;
  auto& h=hist[c];
  for(auto i=h.rbegin();i!=h.rend()&&e.size()<126;++i)
   if(i->first<=r[6]){e.push_back(i->second);a.push_back(abs(i->second));}
  double q=NAN,B=NAN,lo=NAN,hi=NAN,s=NAN;
  if(status=="ok"&&e.size()<60)status="warmup";
  if(pit&&blind&&v>0&&e.size()>=60){
   q=quant(a,.90);lo=v*exp(quant(e,.05)/1e4);hi=v*exp(quant(e,.95)/1e4);
  }
  if(status=="ok"){
   int z=signof(r[10],r[11]);
   B=1e4*(z>0?log(u/v):z<0?log(v/l):max(log(u/v),log(v/l)));
   s=1e4*abs(log(p/v))-q;
   int err=y=="NA"?-1:int(z!=signof(r[10],y));
   if(d!="20261228"&&d!="20261229")
    groups[{d,g}].push_back({c,{s,s-B,s-num(r[14]),s-num(r[15])},err});
   else status="diagnostic";
  }
  if(pit&&blind&&lag>0&&num(r[9])>0&&v>0&&y!="NA"&&d!="20261228"&&d!="20261229")
   h.emplace_back(it->second[3],1e4*log(num(y)/v));
  out<<mode<<' '<<d<<' '<<c<<' '<<g<<' '<<status<<' '<<lag;
  for(auto x:{r[10],r[9],r[11],y})out<<' '<<x;
  for(double x:{q,B,lo,hi})out<<' '<<x;
  for(int i:{16,17,18,19})out<<' '<<r[i];
  out<<' '<<s<<' '<<r[14]<<' '<<r[15]<<' '<<r[20]<<' '<<int(pit&&blind&&lag>0&&num(r[9])>0&&d!="20261228"&&d!="20261229")<<'\n';
 }
 for(auto& [key,v]:groups){
  if(v.size()<5)continue;
  map<string,vector<int>> keep;
  for(int j=0;j<4;++j){
   bool ok=all_of(v.begin(),v.end(),[&](auto& x){return isfinite(x.score[j]);});
   if(ok)sort(v.begin(),v.end(),[&](auto& a,auto& b){
    return a.score[j]==b.score[j]?a.code<b.code:a.score[j]>b.score[j];});
   for(size_t i=0;i<v.size();++i)keep[v[i].code].push_back(ok?int(i<v.size()*4/5):-1);
  }
  for(auto& x:v){
   sel<<key.first<<' '<<key.second<<' '<<x.code<<' '<<x.error;
   for(int z:keep[x.code])sel<<' '<<z;
   sel<<'\n';
  }
 }
 check(out.good()&&sel.good());
}catch(...){cerr<<"replay failed\n";return 1;}
