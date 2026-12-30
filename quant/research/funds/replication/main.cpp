#include "source.hpp"
struct Output {string nav,size,coverage;};
Output parse(const string&s,string c,string at){
 require(valid(c)&&field(s,"fS_code")==c);
 auto hash=digest(s);auto rows=field(s,"Data_netWorthTrend");require(rows.is_array()&&!rows.empty());
 ostringstream n,z,cv;n<<setprecision(14);z<<setprecision(15);
 string first,last;double index=1;int events=0;
 for(auto&r:rows){
  require(r.at("x").is_number_integer());long long ms=r.at("x");
  require(ms>0&&(ms+28800000)%86400000==0);
  auto d=stamp(ms/1000+28800,"%F");require(d>last&&d<=stamp(time(nullptr)+28800,"%F"));
  double nav=r.at("y").get<double>();require(nav>0&&isfinite(nav));
  string u=r.value("unitMoney",""),e=u.empty()?"none":u.starts_with("分红")?"dividend":u.starts_with("拆分")?"split":"unknown";
  events+=!u.empty();n<<c<<','<<d<<','<<nav<<',';
  if(last.empty())first=d;
  else {double ret=r.at("equityReturn").get<double>();require(ret>-100&&isfinite(ret));index*=1+ret/100;require(isfinite(index)&&index>0);n<<ret;}
  n<<','<<index<<','<<e<<','<<at<<','<<at<<','<<hash<<",0\n";last=d;
 }
 auto sc=field(s,"Data_fluctuationScale");
 for(size_t i=0;i<sc.at("categories").size();++i){
  auto y=sc.at("series").at(i).at("y");if(!y.is_number()||y.get<double>()<=0)continue;
  string date=sc["categories"][i];require(date.size()==10&&date.find_first_not_of("0123456789-")==string::npos);
  z<<c<<','<<date<<','<<y.get<double>()*1e8<<",,"<<at<<','<<hash<<'\n';
 }
 cv<<c<<','<<first<<','<<last<<','<<rows.size()<<','<<events<<','<<hash<<'\n';
 return {n.str(),z.str(),cv.str()};
}
int main(int argc,char**argv)try{
 if(argc==2&&string(argv[1])=="--test"){require(valid("510300")&&!valid("12345/")&&field("var x = [2];","x")[0]==2);return 0;}
 require(argc==4);fs::path root=argv[1];ifstream file(argv[2]);require(bool(file));
 string mode=argv[3];require(mode=="update"||mode=="offline"||mode=="seed");
 string nav="code,date,nav,return_pct,adjusted_nav,event,available_at,received_at,source_version,pit\n";
 string sz="code,date,aum_cny,announced_at,received_at,source_version\n",cv="code,first,last,rows,events,source_version\n";
 set<string> codes;string c;while(file>>c){require(valid(c));codes.insert(c);}require(!codes.empty());
 int errors=0;
 for(auto&code:codes)try{
  auto dir=root/"raw"/code;auto ptr=dir/"latest";string at,s;
  if(mode=="update"||(mode=="seed"&&!fs::exists(ptr))){
   this_thread::sleep_for(chrono::milliseconds(1300));
   s=get("https://fund.eastmoney.com/pingzhongdata/"+code+".js");at=stamp(time(nullptr));
   if(fs::exists(dir/(digest(s)+".utc")))at=read(dir/(digest(s)+".utc"));
  }else{
   auto hash=read(ptr);require(hash.size()==64&&hash.find_first_not_of("0123456789abcdef")==string::npos);
   s=read(dir/(hash+".js"));require(digest(s)==hash);at=read(dir/(hash+".utc"));
  }
  auto o=parse(s,code,at);auto hash=digest(s);
  if(mode!="offline"&&(!fs::exists(ptr)||read(ptr)!=hash)){
   put(dir/(hash+".js"),s);put(dir/(hash+".utc"),at);put(ptr,hash);
  }
  nav+=o.nav;sz+=o.size;cv+=o.coverage;cout<<o.coverage<<flush;
 }catch(const logic_error&){throw;}catch(const exception&ex){cerr<<code<<" "<<ex.what()<<endl;++errors;}
 if(!errors){put(root/"train/nav.csv",nav);put(root/"universe/size.csv",sz);put(root/"coverage.csv",cv);}
 return errors?2:0;
}catch(const exception&e){cerr<<e.what()<<endl;return 1;}
