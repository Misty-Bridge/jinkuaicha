#include "receipt.hpp"
using namespace receipts;
static string input(){
 string b;char buf[8192];
 while(cin){cin.read(buf,sizeof(buf));b.append(buf,cin.gcount());need(b.size()<=limit);}
 need(cin.eof());return b;
}
static void publish(State&st,const string&arg,bool first_only){
 auto start=now();
 const auto src=str(st.policy,"source");st.permission(src,start);
 need(arg.size()==8);
 const auto d=arg.substr(0,4)+"-"+arg.substr(4,2)+"-"+arg.substr(6);
 auto dt=receipts::day(d);
 need(dt<=bj(start)&&scheduled(dt).has_value());
 st.check_year(dt,start);
 bool trading=scheduled(dt)==true;
 if(first_only)need(trading);else need(dt==bj(start));
 auto prev=trading&&!first_only?prior(dt):"";
 if(!prev.empty())st.check_year(receipts::day(prev),start);
 J funds=J::object(),latest=J::object(),blocked=J::object();
 map<string,string> newest;
 map<string,J> first;
 for(I i=1;i<=st.count;++i){
  auto e=st.from(i);
  if(e.at("scope")!="forward"||e.at("source")!=src||e.at("series")!=st.policy.at("series")||
      e.at("policy_hash")!=st.policy_hash)continue;
  I verified=number(e,"validated_ms");need(verified<=start);
#ifdef FUND_RECEIPT_CALENDAR
  receipts::hash(str(e,"calendar_approval_sha256"));
  const auto &pins=e.at("calendar_versions");need(pins.is_object()&&!pins.empty());
  for(const auto&[y,value]:pins.items()){
   need(y.size()==4&&y.find_first_not_of("0123456789")==string::npos);
   st.check_year(receipts::day(y+"-01-01"),start);
   need(st.verified_calendars.at(stoi(y))==value.get<string>());
  }
#endif
  for(auto&r:e.at("rows")){
   auto c=str(r,"code"),date=str(r,"date");
   if(r.at("type")=="nav"){
    const auto session=flag(r,"session");
    if(!first_only&&date<=d&&date>=newest[c]){
     newest[c]=date;
     latest.erase(c);blocked.erase(c);
     if(!flag(r,"confirmed")||!flag(r,"unit_verified")){
      blocked[c]="nav_unverified";
     }else{
      latest[c]={{"day",compact(date)},{"nav",r.at("nav")},{"value",decimal(str(r,"nav"))},
                 {"unit",r.at("unit")},{"session",session},{"same_unit",flag(r,"same_unit")},
                 {"version",r.at("source_version")},{"effective_ms",number(r,"effective_ms")},
                 {"received_ms",number(e,"received_ms")},{"validated_ms",verified}};
      if(!session)blocked[c]="non_session_nav_unaligned";
      else if(!flag(r,"same_unit"))blocked[c]="unit_not_comparable";
      else if(trading&&date>prev)blocked[c]="newer_session_nav";
     }
    }
    if(session&&flag(r,"first_verified")&&(first_only?date==d:(date<=d&&date>=ymd(dt-days(13))))){
     st.check_year(receipts::day(date),start);
     auto&batch=first[date];
     need(!batch.contains(c));
     batch[c]={{"first_verified",true},{"nav",r.at("nav")},{"first_visible_ms",r.at("first_visible_ms")},
               {"received_ms",e.at("received_ms")},{"validated_ms",verified},{"source_version",r.at("source_version")}};
    }
    if(session&&date==prev){
     if(!flag(r,"confirmed")||!flag(r,"unit_verified")||!flag(r,"same_unit")){if(funds.contains(c))funds[c].erase("anchor");continue;}
     funds[c]["anchor"]={{"day",compact(prev)},{"value",decimal(str(r,"nav"))},
                           {"visible_ms",verified},{"version",r.at("source_version")}};
    }
   }
   if(!first_only&&trading&&date==d&&r.at("type")=="actions"){
    if(!flag(r,"action_verified")||number(r,"expires_ms")<=start){
     if(funds.contains(c))funds[c].erase("actions");
    }else funds[c]["actions"]={{"verified",true},{"validated_ms",verified},{"version",r.at("source_version")},
                                {"split",r.at("split")},{"dividend",r.at("dividend")},{"expires_ms",r.at("expires_ms")}};
   }
  }
 }
 J out={{"schema","ml07.c5.v1"},{"authorized",true},{"allow_derived_display",true},{"scope","forward"},
        {"series",st.policy.at("series")},{"day",arg},{"roster_hash",st.roster},{"funds",J::object()},{"first",J::array()}};
 for(auto&[date,rows]:first){
  J batch={{"authorized",true},{"day",compact(date)},{"series",st.policy.at("series")},{"funds",rows}};
  batch["version"]=digest(batch.dump());
  out["first"].push_back(batch);
 }
 st.check_pins(now());
 auto ready=now();need(ready>=start&&bj(ready)==bj(start));st.permission(src,ready);
 if(first_only){
  need(out.at("first").size()==1);cout<<out.at("first")[0].dump()<<'\n';return;
 }
 for(auto&[code,q]:funds.items()){
  if(!q.contains("anchor")||blocked.contains(code))continue;
  if(q.contains("actions")&&number(q.at("actions"),"expires_ms")<=ready)q.erase("actions");
  out["funds"][code]=q;
 }
 out["latest_nav"]=latest;out["blocked"]=blocked;
 out["calendar_versions"]=st.calendar_versions();out["calendar_approval_sha256"]=st.approval_hash;
 out["policy_hash"]=st.policy_hash;out["identity_hash"]=st.identity_hash;out["head_sha256"]=st.head;
 out["sequence"]=st.count;
 out["received_ms"]=start;out["validated_ms"]=ready;out["generated_ms"]=ready;
 out["version"]=digest(out.dump());
 need(out.dump().size()<=limit);cout<<out.dump()<<'\n';
}
int main(int argc,char**argv)try{
 ::umask(0077);need(argc>=3);
 const string cmd=argv[1];fs::path root=argv[2];
 if(cmd=="init"){need(argc==5);init(root,argv[3],argv[4]);return 0;}
 const bool writer=cmd=="ingest"||cmd=="sync";
 Guard guard(root,writer);State st(root);st.load();
 if(cmd=="ingest"){
  need(argc==3);auto raw=input();I got=now();
  auto seq=ingest(st,parse(raw),got,0);
  cout<<seq<<" "<<str(st.from(seq),"version")<<'\n';
 }else if(cmd=="sync"){
  need(argc==4);fs::path inbox=argv[3];need(fs::is_directory(inbox)&&!fs::is_symlink(inbox));
  // One immutable producer stream per inbox; committed files may be replayed unchanged.
  vector<fs::path> files;
  for(auto&it:fs::directory_iterator(inbox)){
   if(it.path().extension()==".partial")continue;
   need(it.is_regular_file()&&!it.is_symlink()&&it.path().extension()==".json");
   files.push_back(it.path());
  }
  sort(files.begin(),files.end());need(!files.empty());
  string stream;I cursor=0,accepted=0;
  for(auto&p:files){
   auto raw=bytes(p);auto at=now();auto j=parse(raw);
   auto current=str(j,"scope")+"/"+str(j,"source");
   if(stream.empty())stream=current;
   need(stream==current&&p.filename()==label(number(j,"source_sequence")));
   auto n=number(j,"source_sequence");need(!cursor||n==cursor+1);cursor=n;
   auto prev=st.count;ingest(st,j,at,0);
   if(st.count!=prev&&++accepted>=32)break;
  }
  cout<<st.count<<" "<<accepted<<'\n';
 }else if(cmd=="replay"){
  need(argc==3);
  for(I i=1;i<=st.count;++i)cout<<st.from(i).dump()<<'\n';
 }else if(cmd=="export"||cmd=="first"){
  need(argc==4);publish(st,argv[3],cmd=="first");
 }else throw runtime_error("usage");
 return 0;
}catch(...){cerr<<"fund-receipts: no verified output; inspect input, order, lock and scope\n";return 2;}
