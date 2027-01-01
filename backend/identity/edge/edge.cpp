#include <httplib.h>
#include <nlohmann/json.hpp>
#include <sys/random.h>
#include <ctime>
#include <chrono>
#include <set>
#include <map>
#include <csignal>
using namespace std;
using J=nlohmann::json;
using namespace httplib;
using MS=chrono::milliseconds;
long long nowms(){return chrono::duration_cast<MS>(chrono::system_clock::now().time_since_epoch()).count();}
string trim(string x){auto a=x.find_first_not_of(" \t");return a==string::npos?"":x.substr(a,x.find_last_not_of(" \t")-a+1);}
string lower(string x){for(auto& c:x)if(c>='A'&&c<='Z')c+=32;return x;}
string mime(string x){return lower(trim(x.substr(0,x.find(';'))));}
string uuid(){
 unsigned char a[16];if(getrandom(a,16,0)!=16)throw 502;
 a[6]=(a[6]&15)|64;a[8]=(a[8]&63)|128;
 string s;auto hex="0123456789abcdef";
 for(int i=0;i<16;++i){if(i==4||i==6||i==8||i==10)s+='-';s+=hex[a[i]>>4];s+=hex[a[i]&15];}return s;
}
string iso(long long ms){
 time_t t=ms/1000;tm x{};char s[64];if(!gmtime_r(&t,&x)||strftime(s,sizeof s,"%Y-%m-%dT%H:%M:%S",&x)!=19)throw 502;
 return string(s)+"."+to_string(1000+ms%1000).substr(1)+"Z";
}
long long endtime(string s){
 if(s.size()!=24)throw 502;
 tm x{};auto p=strptime(s.c_str(),"%Y-%m-%dT%H:%M:%S",&x);
 if(!p||p!=s.data()+19)throw 502;
 long long t=timegm(&x)*1000LL+stoi(s.substr(20,3));if(iso(t)!=s)throw 502;
 return min(t,nowms()+86400000LL);
}
void noTokens(const J& j,int n=0){
 if(n>48||j.contains("token"))throw 502;
 if(j.is_structured())for(auto& v:j)noTokens(v,n+1);
}
const string attrs="; Path=/; Secure; HttpOnly; SameSite=Strict";
const map<string,set<string>> verbs={
 {"auth/capabilities",{"GET"}},{"auth/login",{"POST"}},{"auth/logout",{"POST"}},{"auth/me",{"GET","PATCH"}},
 {"auth/password",{"POST"}},{"auth/close",{"POST"}},{"auth/avatar",{"GET","PUT"}},{"auth/register",{"POST"}},
 {"auth/recover",{"POST"}},{"auth/verify",{"POST"}},{"auth/reset",{"POST"}},{"watchlist",{"GET","POST"}},
 {"settings",{"GET","PUT"}},{"admin/users",{"GET"}}
};
void route(const Request&q,Response&r){
 r.set_header("Cache-Control","private, no-store");r.set_header("Vary","Origin");r.set_header("X-Content-Type-Options","nosniff");
 r.set_header("Referrer-Policy","no-referrer");
 string origin=q.get_header_value("Origin");
 bool www=origin=="https://www.jinkuaicha.com";
 if(q.get_header_value_count("Origin")!=1||(!www&&origin!="https://jinkuaicha.com"))throw 403;
 r.set_header("Access-Control-Allow-Origin",origin);r.set_header("Access-Control-Allow-Credentials","true");
 for(auto x:{"Cookie","Content-Type","X-JKC-Session","Sec-Fetch-Site","Access-Control-Request-Headers","Access-Control-Request-Method"})if(q.get_header_value_count(x)>1)throw 400;
 if(q.has_header("Authorization")||q.has_header("Content-Encoding"))throw 403;
 auto site=q.get_header_value("Sec-Fetch-Site");if(!site.empty()&&site!="same-site")throw 403;
 const string prefix="/account-edge/v1/";
 if(!q.target.starts_with(prefix))throw 404;
 auto raw=q.target.substr(prefix.size()),key=raw.substr(0,raw.find('?'));
 if(raw!=key&&(key!="admin/users"||!regex_match(raw,regex("admin/users[?]after=[a-f0-9]{8}(-[a-f0-9]{4}){3}-[a-f0-9]{12}"))))throw 400;
 bool opts=q.method=="OPTIONS";auto m=opts?q.get_header_value("Access-Control-Request-Method"):q.method;
 if(regex_match(key,regex("watchlist/[0-9]{6}"))){if(m!="DELETE")throw 405;}
 else{if(!verbs.count(key))throw 404;if(!verbs.at(key).count(m))throw 405;}
 if(opts){
  istringstream h(q.get_header_value("Access-Control-Request-Headers"));string f;
  const set<string> ok={"accept","content-type","x-jkc-session","cache-control","pragma"};
  while(getline(h,f,','))if(!ok.count(trim(lower(f))))throw 403;
  r.set_header("Access-Control-Allow-Methods","GET, POST, PUT, PATCH, DELETE");
  r.set_header("Access-Control-Allow-Headers","Accept, Content-Type, X-JKC-Session, Cache-Control, Pragma");
  r.status=204;return;
 }
 bool caps=key=="auth/capabilities",me=key=="auth/me"&&m=="GET",avatar=key=="auth/avatar";
 bool login=key=="auth/login"||key=="auth/register"||key=="auth/verify";
 bool pub=login||key=="auth/recover"||key=="auth/reset";
 string name=www?"__Host-jkc-www=":"__Host-jkc-root=";
 string tag=q.get_header_value("X-JKC-Session"),token,id;long long end=0;
 if(!pub&&!caps){
  istringstream stream(q.get_header_value("Cookie"));string v;int n=0;
  while(getline(stream,v,';')){
   v=trim(v);if(!v.starts_with(name))continue;
   v.erase(0,name.size());smatch match;
   if(++n>1||!regex_match(v,match,regex("([0-9a-f]{64})[.]([0-9]{13})[.]([0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12})")))throw 401;
   token=match[1];end=stoll(match[2]);id=match[3];
  }
  if(n!=1||end<=nowms()||((!me||!tag.empty())&&tag!=id))throw 401;
 }else if(!tag.empty()&&!caps)throw 401;
 if(key=="auth/logout")r.set_header("Set-Cookie",name+"; Max-Age=0"+attrs);
 if(!q.body.empty()&&(m=="GET"||mime(q.get_header_value("Content-Type"))!=(avatar?"image/png":"application/json")))throw 415;
 Client client("127.0.0.1",18193);client.set_connection_timeout(1);client.set_read_timeout(13);client.set_write_timeout(3);
 client.set_max_timeout(caps?8000:14000);client.set_keep_alive(false);client.set_follow_location(false);client.set_decompress(false);
 Request a;a.method=m;a.path="/api/v1/"+raw;a.body=q.body;
 a.set_header("Accept",avatar?"image/png, application/json":"application/json");a.set_header("Cache-Control","no-store");
 if(q.has_header("Content-Type"))a.set_header("Content-Type",q.get_header_value("Content-Type"));
 if(!token.empty())a.set_header("Authorization","Bearer "+token);
 auto res=client.send(a);
 if(!res||res->status<200||(res->status>=300&&res->status<400)||res->status>599)throw caps?503:502;
 r.status=res->status;bool ok=r.status<300;
 auto type=mime(res->get_header_value("Content-Type"));
 if(avatar&&m=="GET"&&ok&&type=="image/png"){r.set_content(res->body,"image/png");return;}
 if(type!="application/json")throw 502;
 auto j=J::parse(res->body);if(!j.is_object()||!j.contains("code")||!j.at("code").is_number())throw 502;
 bool success=ok&&j["code"]==0;if(success&&!j.contains("data"))throw 502;
 string cookie;
 if(caps){
  if(!success||r.status!=200||j.at("data").value("mode","")!="accounts")throw 503;
  auto d=j.at("data");J c={{"mode","accounts"},{"management",false},{"rules",false}};
  for(auto k:{"registration","recovery","avatars"}){if(!d.at(k).is_boolean())throw 503;c[k]=d.at(k);}
  j={{"code",0},{"data",c}};
 }else if(success){
  auto &d=j.at("data");
  if(login&&d.contains("token")){
   token=d.at("token").get<string>();if(!regex_match(token,regex("[a-f0-9]{64}"))||!d.at("user").is_object())throw 502;
   end=endtime(d.at("expires_at").get<string>());auto sec=(end-nowms())/1000;if(sec<1)throw 502;
   id=uuid();cookie=name+token+"."+to_string(end)+"."+id+"; Max-Age="+to_string(sec)+attrs;
   J user=d.at("user");j={{"code",0},{"data",{{"user",user},{"expires_at",iso(end)},{"session_id",id}}}};
  }else if(me){d["session_id"]=id;d["expires_at"]=iso(end);j={{"code",0},{"data",J(d)}};}
  else if(key=="auth/password"||key=="auth/close"||key=="auth/reset")cookie=name+"; Max-Age=0"+attrs;
 }
 noTokens(j);r.set_content(j.dump(),"application/json; charset=utf-8");
 if(!cookie.empty())r.set_header("Set-Cookie",cookie);
}
int main(){
 signal(SIGPIPE,SIG_IGN);Server app;
 app.new_task_queue=[](){return new ThreadPool(5);};
 app.set_payload_max_length(1048576);app.set_read_timeout(6);app.set_write_timeout(5);app.set_keep_alive_max_count(1);
 auto f=[](const Request&q,Response&r){int s=0;try{route(q,r);return;}catch(int e){s=e;}catch(...){s=502;}
 r.status=s;r.set_content(J{{"code",s},{"message","接口暂不可用"}}.dump(),"application/json; charset=utf-8");};
 const string path=R"(/account-edge/v1/.*)";
 app.Get(path,f).Post(path,f).Put(path,f).Patch(path,f).Delete(path,f).Options(path,f);
 return app.listen("127.0.0.1",18195)?0:1;
}
