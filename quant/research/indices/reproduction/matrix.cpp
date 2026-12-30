#include <nlohmann/json.hpp>
#include <fstream>
#include <iostream>
#include <filesystem>
#include <iomanip>
#include <set>
using namespace std;
using J=nlohmann::json;
using Panel=map<string,map<string,string>>;
int main(int argc,char**argv){
 if(argc<2)return 1;
 Panel p;map<string,string> group,name;
 ifstream f(argv[1]);string g,k;
 while(f>>g>>k)group.emplace(k,g);
 set<string> dates;
 for(auto& entry:filesystem::directory_iterator("raw")){
 auto path=entry.path();string fn=path.filename();string id=fn.substr(0,fn.find('_'));
 if(!group.count(id)||path.extension()==".tmp")continue;
 ifstream in(path);map<string,string> values;
 try{
 if(group[id]=="fred"||group[id]=="fx"){
 string l;getline(in,l);if(l.find(","+id)==string::npos)throw invalid_argument("header");
 while(getline(in,l)){if(l.ends_with('\r'))l.pop_back();if(l.size()>11&&l[11]!='.'&&stod(l.substr(11))>0)values.emplace(l.substr(0,10),l.substr(11));}
 name[id]=id;
 }else{
 auto x=J::parse(in).at("data").at(id);
 auto q=x.at("qt").at(id);
 if(id!="hkHSI"&&q.at(2)!=id.substr(2))throw invalid_argument("wrong code");
 name[id]=q.at(1);
 string last;
 for(auto&r:x.at("day")){
 string d=r.at(0),s=r.at(2);
 if(d.size()!=10||d<=last||!(stod(s)>0&&isfinite(stod(s))))throw invalid_argument("invalid bar");
 last=d;values.emplace(d,s);
 }}
 if(values.empty())throw invalid_argument("empty");
 }catch(exception&e){cerr<<fn<<" rejected "<<e.what()<<'\n';continue;}
 for(auto&[d,s]:values){
 auto [it,ok]=p[id].emplace(d,s);
 if(!ok&&stod(it->second)!=stod(s)){cerr<<"revision "<<id<<" "<<d<<endl;return 2;}
 dates.insert(d);
 }
 }
 if(!p.count("sh000300"))return 3;
 ofstream cat("catalog.csv"),lev("levels.csv"),ret("returns.csv"),foreign("external.csv");
 cat<<"id,group,name\n";ret<<setprecision(15);
 for(auto*o:{&lev,&ret,&foreign})*o<<"date";
 vector<string> cn,ext;
 for(auto&[i,v]:p){
 cat<<i<<","<<group[i]<<","<<name[i]<<"\n";
 if(i.starts_with("sh")||i.starts_with("sz")){cn.push_back(i);lev<<","<<i;ret<<","<<i;}
 else{ext.push_back(i);foreign<<","<<i;}
 }
 string prev;
 for(auto&d:dates){
 if(d<"2010-01-01")continue;
 foreign<<"\n"<<d;
 for(auto&i:ext)foreign<<","<<(p[i].contains(d)?p[i].at(d):"");
 if(!p.at("sh000300").contains(d))continue;
 lev<<"\n"<<d;ret<<"\n"<<d;
 for(auto&i:cn){
 auto&v=p[i];lev<<",";ret<<",";
 if(v.contains(d)){lev<<v.at(d);if(v.contains(prev))ret<<stod(v.at(d))/stod(v.at(prev))-1;}
 }
 prev=d;
 }
 for(auto*o:{&lev,&ret,&foreign})*o<<"\n";
}
