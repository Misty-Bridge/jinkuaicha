#pragma once
// Local, single-writer public-market evidence only. No network or credential handling.
#define FUND_NO_HTTP
#include "source.hpp"
#include <cn_calendar.hpp>
#ifdef FUND_RECEIPT_CALENDAR
#include <calendar_reader.hpp>
#endif
#include <charconv>
#include <algorithm>
#include <vector>
#include <memory>
#include <limits>
#include <openssl/evp.h>
#include <map>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
namespace receipts {
using I=long long;
using namespace std::chrono;
inline const string genesis(64,'0');
constexpr size_t limit=4*1024*1024;
#ifdef FUND_RECEIPT_PAPER
// Compiled only in local test executables. The installed executable uses the OS clock.
inline I now(){
 const char* t=std::getenv("FUND_SYNTHETIC_CLOCK_MS");
 return t?std::stoll(t):1798596000000LL;
}
#else
inline I now(){return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();}
#endif
inline string ymd(sys_days d){return stamp(duration_cast<seconds>(d.time_since_epoch()).count(),"%F");}
inline sys_days day(const string& s){
 tm x{};require(s.size()==10&&strptime(s.c_str(),"%F",&x));
 auto d=floor<days>(sys_seconds(seconds(timegm(&x))));
 require(ymd(d)==s);return d;
}
inline sys_days bj(I ms){return floor<days>(sys_time<milliseconds>(milliseconds(ms))+hours(8));}
inline string compact(const string& s){auto d=day(s);return stamp(duration_cast<seconds>(d.time_since_epoch()).count(),"%Y%m%d");}
inline optional<bool> scheduled(sys_days d){
#if defined(FUND_RECEIPT_PAPER) && defined(FUND_RECEIPT_HISTORICAL)
 // The production calendar cannot authorize 2023. Only three explicit test fixtures.
 if(d==day("2023-12-29"))return true;
 if(d==day("2023-12-30")||d==day("2023-12-31"))return false;
#endif
 return idx::cn_session(d);
}
inline string prior(sys_days d){
 for(int i=1;i<=20;++i){
  auto prev=d-days(i);auto trading=scheduled(prev);require(trading.has_value());
  if(*trading)return ymd(prev);
 }
 throw runtime_error("calendar");
}
inline void need(bool ok){require(ok);}
inline void hash(const string& h){need(h.size()==64&&h.find_first_not_of("0123456789abcdef")==string::npos&&h!=genesis);}
inline bool flag(const J& j,const char*k){need(j.at(k).is_boolean());return j.at(k)==true;}
inline I number(const J& j,const char*k){
 auto &q=j.at(k);need(q.is_number_integer());
 if(q.is_number_unsigned())need(q.get<unsigned long long>()<=static_cast<unsigned long long>(numeric_limits<I>::max()));
 auto x=q.get<I>();need(x>0);return x;
}
inline string str(const J& j,const char*k){auto v=j.at(k).get<string>();need(!v.empty());return v;}
inline void keys(const J& j,initializer_list<string_view> names){
 need(j.is_object());
 for(auto &[k,v]:j.items())need(find(names.begin(),names.end(),k)!=names.end());
}
inline double decimal(const string&s,bool zero=false){
 auto dot=s.find('.');
 need(s.size()<=24&&!s.empty()&&s.find_first_not_of("0123456789.")==string::npos);
 need(dot!=0&&dot!=s.size()-1&&(dot==string::npos||s.size()-dot<=13));
 need(s[0]!='0'||s.size()==1||dot==1);
 double x=0;auto p=from_chars(s.data(),s.data()+s.size(),x,chars_format::fixed);
 need(p.ec==errc{}&&p.ptr==s.data()+s.size()&&isfinite(x)&&x<=1e7&&(x>=1e-8||(zero&&x==0)));
 return x;
}
inline J parse(const string& b){
 need(!b.empty()&&b.size()<=limit);
 vector<set<string>> fields;
 return J::parse(b,[&](int depth,J::parse_event_t ev,J &value){
   need(depth<=24);
   if(ev==J::parse_event_t::object_start)fields.emplace_back();
   if(ev==J::parse_event_t::key)need(!fields.empty()&&fields.back().insert(value.get<string>()).second);
   if(ev==J::parse_event_t::object_end){need(!fields.empty());fields.pop_back();}
   return true;});
}
inline string bytes(const fs::path&p){
 need(!fs::is_symlink(p)&&fs::is_regular_file(p)&&fs::file_size(p)<=limit);
 auto s=read(p);need(s.size()<=limit);return s;
}
struct FD{
 int n;
 explicit FD(int i):n(i){need(n>=0);}
 FD(const FD&)=delete;
 ~FD(){if(n>=0)::close(n);}
};
struct Guard{
 FD f;
 Guard(const fs::path&root,bool write):f(::open((root/".lock").c_str(),(write?O_RDWR|O_CREAT:O_RDONLY)|O_NOFOLLOW|O_CLOEXEC,0600)){
  if(flock(f.n,(write?LOCK_EX:LOCK_SH)|LOCK_NB)!=0)throw runtime_error("busy");
 }
};
inline void atomic(const fs::path&p,const string&s){
 need(!fs::exists(p)&&s.size()<=limit);
 auto tmp=p.string()+".partial";
 FD file(open(tmp.c_str(),O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600));
 for(size_t done=0;done<s.size();){
  ssize_t n=write(file.n,s.data()+done,s.size()-done);
  if(n<0&&errno==EINTR)continue;
  need(n>0);done+=size_t(n);
 }
 need(fsync(file.n)==0);
 need(::rename(tmp.c_str(),p.c_str())==0);
 FD dir(open(p.parent_path().c_str(),O_DIRECTORY|O_RDONLY|O_CLOEXEC));need(fsync(dir.n)==0);
}
inline string label(I seq){
 need(seq>0&&seq<1000000000000LL);
 auto s=to_string(seq);return string(12-s.size(),'0')+s+".json";
}
inline string roster_hash(const fs::path&file,set<string>&codes){
 auto s=bytes(file);istringstream in(s);string code;
 while(in>>code)need(valid(code)&&codes.insert(code).second);
 need(codes.size()==200);return digest(s);
}
inline string file_digest(const fs::path&path){
 need(fs::is_regular_file(path)&&!fs::is_symlink(path)&&fs::file_size(path)<=512*1024*1024);
 ifstream f(path,ios::binary);
 auto ctx=unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)>(EVP_MD_CTX_new(),EVP_MD_CTX_free);
 need(ctx&&EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1);
 char b[65536];
 while(f){f.read(b,sizeof(b));need(EVP_DigestUpdate(ctx.get(),b,f.gcount())==1);}
 unsigned char hash[32];unsigned int n=0;
 need(f.eof()&&EVP_DigestFinal_ex(ctx.get(),hash,&n)==1&&n==32);
 ostringstream out;for(auto v:hash)out<<hex<<setw(2)<<setfill('0')<<int(v);
 return out.str();
}
inline void init(const fs::path&root,const fs::path&list,const fs::path&nav){
 fs::create_directories(root);Guard lock(root,true);fs::create_directories(root/"events");
 set<string> codes;auto h=roster_hash(list,codes);auto nh=file_digest(nav);
 auto file=root/"roster.txt";
 if(fs::exists(file))need(digest(bytes(file))==h);else atomic(file,bytes(list));
 J manifest={{"roster_hash",h},{"baseline_hash",nh},{"size",codes.size()},{"schema","fund-receipts/1"}};
 auto path=root/"manifest.json";
 if(fs::exists(path))need(parse(bytes(path))==manifest);else atomic(path,manifest.dump());
}
struct State {
 fs::path root;set<string> codes;
 string roster,head=genesis,policy_hash;
 J policy;
 I count=0,last_at=0;
 map<string,pair<string,I>> seen;
 map<string,string> latest;
 map<string,I> source_cursor;
 set<string> first_seen,versions;
 map<string,I> observed,verified,published;
 mutable map<int,string> verified_calendars;
 mutable string identity_hash,approval_hash;
 J calendar_versions()const{
  J versions=J::object();
  for(auto &[y,v]:verified_calendars)versions[to_string(y)]=v;
  return versions;
 }
 void check_year(sys_days d,I at)const{
#ifdef FUND_RECEIPT_CALENDAR
  const int y=int(year_month_day(d).year());
  if(verified_calendars.contains(y))return;
  auto b=bytes(root.parent_path()/"calendar"/"approved.json");auto approval=parse(b);
  if(approval_hash.empty())approval_hash=digest(b);
  need(approval_hash==digest(b)&&approval.at("schema")=="cn.exchange.approval.v1");
  auto &allow=approval.at("versions");need(allow.is_object());
  const auto pin=str(allow,to_string(y).c_str());hash(pin);
  const auto c=jkc::calendar::load(root.parent_path(),y,pin,at);
  for(auto&[date,is_open]:c.days.items()){
   const auto local=idx::cn_session(day(date));
   need(local.has_value()&&*local==is_open.get<bool>());
  }
  verified_calendars.emplace(y,pin);
#elif !defined(FUND_RECEIPT_PAPER)
  (void)d;(void)at;throw runtime_error("calendar unavailable");
#else
  (void)d;(void)at;
#endif
 }
 void check_pins(I at)const{
  need(digest(bytes(root/"policy.json"))==policy_hash);
#ifdef FUND_RECEIPT_CALENDAR
  need(approval_hash==digest(bytes(root.parent_path()/"calendar"/"approved.json")));
  for(auto&[year,pin]:verified_calendars)
   need(jkc::calendar::load(root.parent_path(),year,pin,at).version==pin);
#else
  (void)at;
#endif
 }
 explicit State(const fs::path&dir):root(dir){
  need(fs::is_directory(root/"events")&&!fs::is_symlink(root/"events"));
  auto manifest=parse(bytes(root/"manifest.json"));roster=roster_hash(root/"roster.txt",codes);
  need(manifest.at("roster_hash")==roster&&manifest.at("schema")=="fund-receipts/1"&&number(manifest,"size")==200);
  hash(str(manifest,"baseline_hash"));
  if(fs::exists(root/"policy.json")){
   auto b=bytes(root/"policy.json");policy=parse(b);policy_hash=digest(b);
  }
 }
 void permission(const string&src,I at)const{
  need(flag(policy,"authorized")&&flag(policy,"derive")&&flag(policy,"display")&&flag(policy,"roster_verified"));
  need(str(policy,"scope")=="forward"&&str(policy,"source")==src&&str(policy,"roster_hash")==roster);
  hash(str(policy,"series"));hash(str(policy,"authorization_reference"));
  auto input=bytes(root.parent_path()/"selection"/"identity.json");
  if(identity_hash.empty())identity_hash=digest(input);
  need(identity_hash==digest(input));
  auto ident=parse(input);
  need(str(ident,"scope")=="forward"&&str(ident,"series")==str(policy,"series")&&str(ident,"roster_hash")==roster);
  need(str(policy,"baseline_hash")==str(parse(bytes(root/"manifest.json")),"baseline_hash"));
  need(number(policy,"not_before_ms")<=at&&at<number(policy,"expires_ms"));
  check_year(bj(at),at);
 }
 J from(I seq)const{return parse(bytes(root/"events"/label(seq)));}
 void apply(const J&e){
  auto v=str(e,"version");hash(v);auto tmp=e;tmp.erase("version");
  need(digest(tmp.dump())==v&&number(e,"seq")==count+1&&str(e,"previous_hash")==head&&str(e,"roster_hash")==roster);
  I at=number(e,"validated_ms"),got=number(e,"received_ms");need(got>=last_at&&at>=got);
  auto source=str(e,"source"),ref=str(e,"input_hash");hash(ref);
  auto lane=str(e,"scope")+"/"+source;
  auto cursor=number(e,"source_sequence");
  need(cursor==source_cursor[lane]+1);
  need(seen.emplace(lane+"/"+to_string(cursor),make_pair(ref,count+1)).second);
  source_cursor[lane]=cursor;
  need(e.at("rows").is_array()&&!e.at("rows").empty()&&e.at("rows").size()<=500);
  set<string> in_batch;
  for(const auto&r:e.at("rows")){
   string code=str(r,"code");need(codes.contains(code));
   if(e.at("scope")=="forward"){
    auto d=receipts::day(str(r,"date"));
    auto session=scheduled(d);
    need(session.has_value()&&flag(r,"session")==*session&&d<=bj(got));
    if(!*session){
     need(r.at("type")=="nav"&&r.at("return_pct").is_null()&&flag(r,"unit_verified"));
     need(r.at("action")=="unknown"&&!flag(r,"action_verified")&&r.at("split").is_null()&&r.at("dividend").is_null());
    }
   }
   string key=lane+"/"+str(r,"date")+"/"+code+"/"+str(r,"type");
   auto old=latest.find(key);auto prev=old==latest.end()?genesis:old->second;
   need(str(r,"previous_source_version")==prev);
   auto ver=str(r,"source_version");hash(ver);
   need(in_batch.insert(key).second&&versions.insert(key+"/"+ver).second);
   auto rec=number(r,"upstream_received_ms"),ok=number(r,"upstream_verified_ms");
   need(rec<=ok&&ok<=got&&rec>=observed[key]&&ok>=verified[key]);
   observed[key]=rec;verified[key]=ok;
   if(!r.at("effective_ms").is_null()){
    auto pub=number(r,"effective_ms");need(pub<=rec&&pub>=published[key]);published[key]=pub;
   }
   latest[key]=ver;
   if(flag(r,"first_verified"))need(first_seen.insert(key).second);
  }
  head=v;last_at=at;++count;
 }
 void load(){
  I n=0;
  for(auto&f:fs::directory_iterator(root/"events")){
   if(f.path().extension()==".partial")continue;
   need(f.path().extension()==".json"&&f.is_regular_file()&&!f.is_symlink());++n;
  }
  for(I i=1;i<=n;++i)apply(from(i));
 }
};
inline J normalize(const State&st,const J&r,const string&lane,bool live,I got){
 keys(r,{"code","date","type","unit","unit_verified","source_version","previous_source_version","nav","return_pct","kind",
         "first_visible_ms","first_verified","effective_ms","upstream_received_ms","upstream_verified_ms","proof_hash",
         "action","action_verified","dividend","split","complete","expires_ms","confirmed","same_unit","session"});
 string c=str(r,"code"),d=str(r,"date"),type=str(r,"type");
 need(st.codes.contains(c)&&str(r,"unit")=="CNY_per_share"&&(type=="nav"||type=="actions"));
 auto dt=day(d);need(dt<=bj(got));
 const auto session=scheduled(dt);
 if(live){
  st.check_year(dt,got);need(session.has_value());
  if(r.contains("session"))need(flag(r,"session")==*session);
  if(!*session)need(type=="nav"&&r.at("return_pct").is_null());
 }else need(!r.contains("session"));
 auto v=str(r,"source_version");hash(v);
 auto key=lane+"/"+d+"/"+c+"/"+type;
 auto last=st.latest.find(key);
 auto prev=(last==st.latest.end()?genesis:last->second);
 need(str(r,"previous_source_version")==prev&&v!=prev);
 auto rec=number(r,"upstream_received_ms"),ok=number(r,"upstream_verified_ms");
 need(rec<=ok&&ok<=got);
 auto kind=str(r,"kind");need(kind=="first"||kind=="revision"||kind=="history"||kind=="observation");
 bool same_unit=flag(r,"same_unit"),confirmed=flag(r,"confirmed");
 auto verified=flag(r,"unit_verified"),first=flag(r,"first_verified"),action_ok=flag(r,"action_verified");
 need(!first||kind=="first");need(kind!="first"||first);
 if(kind=="revision")need(prev!=genesis);
 if(live){
  hash(str(r,"proof_hash"));
  if(!r.at("effective_ms").is_null())need(number(r,"effective_ms")<=rec);
  if(type=="nav")need(dt<=bj(rec));
 }else need(!first&&!action_ok);
 J x=r;
 if(live){
  x["session"]=*session;
  if(!*session){
   // An annual or half-year valuation can be real without being a market session.
   // A withdrawal of a prior value is also recorded, never backfilled by an older NAV.
   need(verified&&(confirmed||kind=="revision")&&!r.contains("complete")&&!r.contains("expires_ms"));
   need(number(r,"effective_ms")<=rec&&bj(number(r,"effective_ms"))>=dt);
  }
 }
 if(!first)need(r.at("first_visible_ms").is_null());
 if(first){
  auto vis=number(r,"first_visible_ms");
  need(type=="nav"&&verified&&confirmed&&same_unit&&live&&prev==genesis);
  need(number(st.policy,"not_before_ms")<=ok);
  need(vis<=rec&&vis==number(r,"effective_ms")&&bj(vis)>=dt);
 }
 if(type=="nav"){
  decimal(str(r,"nav"));need(!action_ok);
  if(!r.at("return_pct").is_null()){
   need(r.at("return_pct").is_number());double ret=r.at("return_pct");need(isfinite(ret)&&ret>-100&&ret<1e6);
  }
  need(r.at("action")=="unknown"&&r.at("dividend").is_null()&&r.at("split").is_null());
  if(live&&confirmed)need(verified&&kind!="history"&&number(r,"effective_ms")<=rec&&bj(number(r,"effective_ms"))>=dt);
 }else{
  need(!first&&r.at("nav").is_null()&&r.at("return_pct").is_null());
  if(action_ok){
   need(live&&verified&&flag(r,"complete")&&same_unit&&kind!="history");
   need(number(r,"effective_ms")<=rec&&number(r,"expires_ms")>got);
   auto a=str(r,"action");
   double div=decimal(str(r,"dividend"),true),split=decimal(str(r,"split"));
   need(a==(div>0?(split==1?"dividend":"combined"):(split==1?"none":"split")));
   x["dividend"]=div;x["split"]=split;
  }else need(r.at("action")=="unknown"&&r.at("dividend").is_null()&&r.at("split").is_null());
 }
 return x;
}
inline I ingest(State&st,const J&input,I got,I checked){
 keys(input,{"scope","source","source_sequence","roster_hash","rows"});
 string scope=str(input,"scope"),src=str(input,"source"),lane=scope+"/"+src;
 need(!src.empty()&&src.size()<=64&&src.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-")==string::npos);
 need((scope=="forward"||scope=="research")&&str(input,"roster_hash")==st.roster);
 bool live=scope=="forward";
 if(live)st.permission(src,got);
 auto id=number(input,"source_sequence");
 const auto request_hash=digest(input.dump());
 auto k=lane+"/"+to_string(id);auto existing=st.seen.find(k);
 if(existing!=st.seen.end()){need(existing->second.first==request_hash);return existing->second.second;}
 const auto&rows=input.at("rows");need(rows.is_array()&&!rows.empty()&&rows.size()<=500);
 J clean=J::array();set<string> unique;
 for(const auto&r:rows){
  auto x=normalize(st,r,lane,live,got);
  need(unique.insert(str(x,"code")+str(x,"date")+str(x,"type")).second);
  clean.push_back(std::move(x));
 }
 I at=checked?checked:now();
 if(live){
  st.permission(src,at);st.check_pins(at);
  for(const auto&r:clean)if(flag(r,"action_verified"))need(number(r,"expires_ms")>at);
 }
 J e={{"seq",st.count+1},{"roster_hash",st.roster},{"previous_hash",st.head},{"input_hash",request_hash},
      {"received_ms",got},{"validated_ms",at},{"source",src},{"scope",scope},{"source_sequence",id},{"rows",clean},
      {"policy_hash",live?st.policy_hash:""},{"series",live?str(st.policy,"series"):""}};
 if(live){
  e["calendar_versions"]=st.calendar_versions();
  e["calendar_approval_sha256"]=st.approval_hash;
 }
 e["version"]=digest(e.dump());
 st.apply(e);atomic(st.root/"events"/label(st.count),e.dump());return st.count;
}
}
