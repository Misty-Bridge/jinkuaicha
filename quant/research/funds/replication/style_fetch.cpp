#include "source.hpp"
#include <sys/file.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <algorithm>
#include <limits>
#include <vector>
// Narrow, serial research collection following AKShare 1.18.56 stock_report_fund_hold_detail.
// No account, no intraday feed, no scheduled invocations.
static string uri(const string&code,const string&day){
 require(valid(code));
 tm t{};require(strptime(day.c_str(),"%F",&t)&&stamp(timegm(&t),"%F")==day);
 require(day.substr(0,4)>="2020"&&day.substr(0,4)<="2026"&&(day.substr(5)=="09-30"||day.substr(5)=="03-31"));
 return "https://datacenter-web.eastmoney.com/api/data/v1/get?sortColumns=SECURITY_CODE&sortTypes=-1&pageSize=500&pageNumber=1&reportName=RPT_MAINDATA_MAIN_POSITIONDETAILS&columns=ALL&quoteColumns=&filter=%28HOLDER_CODE%3D%22"+code+"%22%29%28REPORT_DATE%3D%27"+day+"%27%29&source=WEB&client=WEB";
}
static string inspect(const string&body,const string&code,const string&day){
 auto x=J::parse(body);
 require(x.is_object()&&x.contains("result"));
 if(x.at("result").is_null())return "unavailable";
 require(x.at("success")==true);
 auto &result=x.at("result");auto&rows=result.at("data");
 if(result.at("pages")!=1||!rows.is_array()||result.at("count")!=rows.size())return "incomplete";
 if(rows.empty())return "empty";
 set<string> seen;
 // Rows below the public top ten may come from company holder disclosures
 // and need not have a fund NAV weight. Never skip past an unverified top row.
 vector<pair<double,const J*>> by_cap;
 for(auto&r:rows){
  require(r.at("HOLDER_CODE")==code&&r.at("REPORT_DATE")==day+" 00:00:00"&&r.at("ORG_TYPE")=="基金");
  auto symbol=r.at("SECUCODE").get<string>();require(!symbol.empty()&&seen.insert(symbol).second);
  if(!r.at("HOLD_MARKET_CAP").is_number())return "unranked";
  double cap=r.at("HOLD_MARKET_CAP");require(isfinite(cap)&&cap>=0);
  by_cap.emplace_back(cap,&r);
 }
 sort(by_cap.begin(),by_cap.end(),[](auto&a,auto&b){return a.first>b.first;});
 if(by_cap.size()<10)return "short";
 if(by_cap.size()>10&&by_cap[9].first==by_cap[10].first)return "boundary_tie";
 double lo=0,hi=numeric_limits<double>::infinity(),sum=0;
 for(size_t i=0;i<10;i++){
  auto&[cap,row]=by_cap[i];auto&weight=row->at("NETASSET_RATIO");
  if(!weight.is_number()||cap<=0)return "unverified_weight";
  double w=weight;require(isfinite(w)&&w>=0&&w<=100);
  if(w<=.005)return "unverified_weight";
  // Conservative rounding to cents of fair value and 0.01 percent of NAV.
  lo=max(lo,(cap-.005)*100/(w+.005));hi=min(hi,(cap+.005)*100/(w-.005));
  sum+=w;
 }
 return lo>hi||sum>100.05?"weight_conflict":"candidate";
}
int main(int argc,char**argv)try{
 if(argc==2&&string(argv[1])=="--test"){
  auto url=uri("510300","2020-09-30");require(url.find("HOLDER_CODE")!=string::npos);
  require(inspect(R"({"result":null})","510300","2020-09-30")=="unavailable");
  bool threw=false;try{uri("1234/5","2020-09-30");}catch(...){threw=true;}require(threw);
  threw=false;try{uri("510300","2020-06-30");}catch(...){threw=true;}require(threw);
  J rows=J::array();
  for(int i=0;i<11;i++)rows.push_back(J{{"HOLDER_CODE","510300"},{"REPORT_DATE","2020-09-30 00:00:00"},
   {"ORG_TYPE","基金"},{"SECUCODE",to_string(600000+i)+".SH"},{"HOLD_MARKET_CAP",1100-i*100},
   {"NETASSET_RATIO",11-i}});
  auto classify=[&]{return inspect(J{{"success",true},{"result",J{{"pages",1},{"count",rows.size()},{"data",rows}}}}.dump(),"510300","2020-09-30");};
  rows.at(10)["NETASSET_RATIO"]=nullptr;require(classify()=="candidate");
  rows.at(0)["NETASSET_RATIO"]=nullptr;require(classify()=="unverified_weight");
  rows.at(0)["NETASSET_RATIO"]=12;require(classify()=="weight_conflict");
  rows.at(10)["HOLD_MARKET_CAP"]=200;require(classify()=="boundary_tie");
  return 0;
 }
 require(argc==5);
 umask(0077);fs::path root=argv[1];string day=argv[3],mode=argv[4];
 require(mode=="seed"||mode=="offline");
 ifstream in(argv[2]);require(bool(in));string c;set<string> codes;
 while(in>>c){uri(c,day);require(codes.insert(c).second);}
 require(!codes.empty()&&codes.size()<=100);
 if(mode=="seed"){
  fs::create_directories(root);int n=open((root/".style-fetch.lock").c_str(),O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
  require(n>=0&&flock(n,LOCK_EX|LOCK_NB)==0);
 }
 int errors=0,streak=0;
 for(auto&code:codes){
  auto p=root/day/code;auto version=p/"version.json";auto raw=p/"source";
  string data,url=uri(code,day);bool missing=!fs::exists(version);
  try{
   if(missing){
    require(mode=="seed");this_thread::sleep_for(chrono::milliseconds(3400));
    data=get(url);
   }else{
    auto m=J::parse(read(version));data=read(raw);
    require(digest(data)==m.at("hash").get<string>()&&m.at("url").get<string>()==url);
   }
   auto at=stamp(time(nullptr));auto status=inspect(data,code,day);
   if(missing){
    put(raw,data);put(version,J{{"url",url},{"at",at},{"hash",digest(data)},{"status",status}}.dump());
   }
   cout<<code<<","<<status<<endl;streak=0;
  }catch(const logic_error&){throw;}
  catch(...){++errors;cerr<<code<<" not verified"<<endl;if(mode=="seed"&&++streak==3)break;}
 }
 return errors?2:0;
}catch(...){cerr<<"style-fetch stopped"<<endl;return 1;}
