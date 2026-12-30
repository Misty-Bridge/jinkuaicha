#include "source.hpp"
int main(int argc,char**argv)try{
 require(argc==4);fs::path root=argv[1];ifstream list(argv[2]);require(bool(list));
 string mode=argv[3];require(mode=="distributions"||mode=="positions");
 string c;set<string> ids;
 while(list>>c)require(valid(c)&&ids.insert(c).second);
 require(ids.size()>0&&ids.size()<=200);
 int errors=0;
 for(auto&code:ids){
  auto dest=root/mode/code;
  if(fs::exists(dest/"source.json"))continue;
  auto url=(mode=="distributions"?"https://fundf10.eastmoney.com/fhsp_":"https://fund.eastmoney.com/")+code+".html";
  this_thread::sleep_for(chrono::milliseconds(1700));
  try{
   auto raw=get(url);auto at=stamp(time(nullptr));auto version=digest(raw);
   require(raw.size()>10000&&raw.find(code)!=string::npos);
   put(dest/(version+".html"),raw);
   put(dest/"source.json",J{{"code",code},{"received_at",at},{"source_version",version},{"url",url}}.dump());
   cout<<code<<" "<<raw.size()<<endl;
  }catch(const logic_error&){throw;}catch(...){cerr<<"unavailable "<<code<<endl;if(++errors>=3)return 2;}
 }
 return errors?2:0;
}catch(...){cerr<<"aborted"<<endl;return 1;}
