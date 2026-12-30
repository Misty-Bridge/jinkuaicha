#include "source.hpp"
#include <sys/file.h>
#include <fcntl.h>
#include <map>
using Series=map<string,J>;
string seqname(long long i){ostringstream s;s<<setfill('0')<<setw(12)<<i<<".json";return s.str();}
string source_time(const string&s){
 auto p=s.find("/*20");require(p!=string::npos&&p<100);
 auto v=s.substr(p+2,19);tm x={};require(strptime(v.c_str(),"%F %T",&x)!=nullptr);
 require(stamp(timegm(&x),"%F %T")==v);v[10]='T';return v+"+08:00";
}
Series normalize(const string&body,const string&code,const string&at){
 require(field(body,"fS_code")==code);
 Series out;string prev;
 auto rows=field(body,"Data_netWorthTrend");require(rows.is_array()&&!rows.empty());
 for(const auto&r:rows){
  require(r.at("x").is_number_integer());auto ms=r.at("x").get<long long>();
  require(ms>0&&ms<4102444800000LL&&(ms+28800000)%86400000==0);
  auto day=stamp(ms/1000+28800,"%F");
  require(day>prev&&day<=at.substr(0,10));
  double n=r.at("y").get<double>(),ret=r.at("equityReturn").get<double>();
  require(n>0&&isfinite(n)&&ret>-100&&isfinite(ret));
  auto u=r.value("unitMoney","");
  out[day]={{"date",day},{"nav",n},{"return_pct",prev.empty()?J(nullptr):J(ret)},
    {"event",u.empty()?"none":u.starts_with("分红")?"dividend":u.starts_with("拆分")?"split":"unknown"}};
  prev=day;
 }
 return out;
}
J delta(const Series&old,const Series&now){
 for(auto&[d,row]:old)require(now.contains(d));
 auto changes=J::array();
 for(auto&[d,row]:now){
  if(old.contains(d)&&old.at(d)==row)continue;
  auto x=row;
  x["kind"]=old.empty()?"baseline":old.contains(d)?"revision":d>old.rbegin()->first?"new":"late_history";
  changes.push_back(x);
 }
 return changes;
}
bool visible(const J&e,string day,string cutoff){
 return e.at("validated_at").get<string>()<cutoff&&e.at("date").get<string>()<day;
}
int main(int argc,char**argv)try{
 if(argc==2&&string(argv[1])=="--test"){
  Series a{{"1",{{"nav",1}}},{"3",{{"nav",3}}}};
  auto b=a;b["1"]["nav"]=2;b["2"]={{"nav",2}};b["4"]={{"nav",4}};
  auto d=delta(a,b);require(d.size()==3&&d[0]["kind"]=="revision"&&d[1]["kind"]=="late_history"&&d[2]["kind"]=="new");
  require(delta(a,a).empty()&&delta({},a)[0]["kind"]=="baseline");
  bool failed=false;try{delta(b,a);}catch(...){failed=true;}require(failed);
  J e={{"validated_at","2026-12-30T01:00:00Z"},{"date","2026-12-29"}};
  require(!visible(e,"2026-12-30","2026-12-30T00:59:59Z")&&!visible(e,"2026-12-30","2026-12-30T01:00:00Z")&&visible(e,"2026-12-30","2026-12-30T01:00:01Z")&&!visible(e,"2026-12-29","2026-12-30T02:00:00Z"));return 0;
 }
 if(argc==5&&string(argv[1])=="--asof"){
  fs::path r=argv[2];string day=argv[3],cutoff=argv[4];
  tm t={};require(strptime(cutoff.c_str(),"%FT%TZ",&t)&&stamp(timegm(&t))==cutoff);
  require(stamp(timegm(&t)+28800,"%F")==day);
  map<string,J> anchors;
  map<string,string> versions;
  string roster,previous;
  size_t size=0;
  for(auto&f:fs::directory_iterator(r/"events"))if(f.path().extension()==".json")++size;
  for(size_t seq=1;seq<=size;seq++){
   auto e=J::parse(read(r/"events"/seqname(seq)));
   string code=e.at("code"),version=e.at("version"),ts=e.at("validated_at");
   require(valid(code)&&e.at("seq")==seq&&version.size()==64&&version.find_first_not_of("0123456789abcdef")==string::npos);
   require(e.at("previous_version")==versions[code]&&ts>=e.at("received_at").get<string>());
   if(seq==1)roster=e.at("input_hash");
   require(ts>=previous&&e.at("input_hash")==roster&&roster.size()==64);
   previous=ts;
   if(ts>=cutoff)break;
   string raw=read(r/"raw"/(version+".js"));
   require(digest(raw)==version&&source_time(raw)==e.at("source_time").get<string>());
   auto series=normalize(raw,code,source_time(raw));
   auto it=series.lower_bound(day);
   if(it!=series.begin()){
    auto x=(--it)->second;
    x["code"]=code;x["validated_at"]=ts;x["version"]=version;x["seq"]=seq;
    x["received_at"]=e.at("received_at");x["input_hash"]=roster;
    x["source_time"]=e.at("source_time");x["published_at"]=nullptr;
    x["formal_eligible"]=false;
    require(visible(x,day,cutoff));anchors[code]=x;
   }
   versions[code]=version;
  }
  cout<<J(anchors).dump()<<endl;return 0;
 }
 require(argc==4);fs::path root=argv[1];int cap=stoi(argv[3]);require(cap>=1&&cap<=10);
 fs::create_directories(root/"events");
 int lock=open((root/".lock").c_str(),O_RDWR|O_CREAT,0600);require(lock>=0&&flock(lock,LOCK_EX|LOCK_NB)==0);
 string input=read(argv[2]);istringstream f(input);string c;set<string> ids;
 while(f>>c)require(valid(c)&&ids.insert(c).second);
 require(!ids.empty());vector<string> codes(ids.begin(),ids.end());
 auto roster=digest(input);long long seq=0;
 for(auto&file:fs::directory_iterator(root/"events"))if(file.path().extension()==".json")seq=max(seq,stoll(file.path().stem().string()));
 if(seq){
  auto last=J::parse(read(root/"events"/seqname(seq)));
  auto code=last.at("code").get<string>();require(valid(code));
  require(last.at("input_hash")==roster);
  require(last.at("validated_at").get<string>()<=stamp(time(nullptr)));
  auto head=J::parse(read(root/"heads"/code));
  require(head.at("seq")==seq&&head.at("version")==last.at("version"));
 }
 auto cursor=root/(roster+".cursor");size_t i=fs::exists(cursor)?stoull(read(cursor)):0;
 int errors=0;
 for(int k=0;k<min(cap,(int)codes.size());k++){
  c=codes[i++%codes.size()];put(cursor,to_string(i));
  try{
   this_thread::sleep_for(chrono::milliseconds(1600));
   auto url="https://fund.eastmoney.com/pingzhongdata/"+c+".js";
   auto body=get(url);auto ts=time(nullptr);auto at=stamp(ts),source=source_time(body);
   require(source<=stamp(ts+28800,"%FT%T+08:00"));
   auto now=normalize(body,c,source);auto version=digest(body);
   auto ptr=root/"heads"/c;Series old;string last;
   if(fs::exists(ptr)){
    auto header=J::parse(read(ptr));last=header.at("version");
    require(last.size()==64&&last.find_first_not_of("0123456789abcdef")==string::npos);
    auto before=read(root/"raw"/(last+".js"));require(digest(before)==last&&source_time(before)<=source);
    old=normalize(before,c,source);
   }
   auto changes=delta(old,now);auto raw=root/"raw"/(version+".js");
   if(!fs::exists(raw))put(raw,body);else require(digest(read(raw))==version);
   auto checked=stamp(time(nullptr));require(checked>=at);
   J event={{"seq",++seq},{"code",c},{"source_time",source},{"published_at",nullptr},
    {"received_at",at},{"validated_at",checked},{"version",version},{"input_hash",roster},
    {"url",url},{"previous_version",last},{"changes",changes},{"formal_eligible",false}};
   auto file=root/"events"/seqname(seq);require(!fs::exists(file));put(file,event.dump());
   put(ptr,J{{"seq",seq},{"version",version}}.dump());
   cout<<seq<<" "<<c<<" "<<source<<" "<<at<<" "<<changes.size()<<endl;
  }catch(const logic_error&){throw;}catch(...){cerr<<"unverified "<<c<<endl;++errors;}
 }
 return errors?2:0;
}catch(...){cerr<<"aborted"<<endl;return 1;}
