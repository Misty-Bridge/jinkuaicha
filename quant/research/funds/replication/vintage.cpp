#include "source.hpp"
// Retain original responses even if legacy scale or return fields are unavailable.
int main(int argc,char** argv) try {
 require(argc==3);
 fs::path root=argv[1]; ifstream input(argv[2]); require(bool(input));
 string c;set<string> seen;int errors=0,streak=0;
 while(input>>c){
  require(valid(c)&&seen.insert(c).second&&seen.size()<=320);
  auto path=root/"raw"/c;
  if(fs::exists(path/"latest"))continue;
  this_thread::sleep_for(chrono::milliseconds(1650));
  try{
   auto body=get("https://fund.eastmoney.com/pingzhongdata/"+c+".js");
   auto at=stamp(time(nullptr));auto v=digest(body);
   require(field(body,"fS_code")==c);
   auto data=field(body,"Data_netWorthTrend");
   require(data.is_array()&&!data.empty());
   put(path/(v+".js"),body);put(path/(v+".utc"),at);put(path/"latest",v);
   cout<<c<<" "<<data.size()<<endl;streak=0;
  }catch(const logic_error&){throw;}catch(...){
   cerr<<c<<" missing"<<endl;errors++;if(++streak>=3)return 2;
  }
 }
 return errors?2:0;
}catch(...){cerr<<"stopped"<<endl;return 1;}
