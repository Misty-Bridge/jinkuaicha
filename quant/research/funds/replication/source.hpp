#pragma once
#ifdef ML07_HTTP_ENABLED
#include <curl/curl.h>
#endif
#include <openssl/sha.h>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <chrono>
#include <cmath>
#include <set>
using namespace std;
namespace fs=std::filesystem;
using J=nlohmann::json;
void require(bool b){if(!b) throw runtime_error("invalid source");}
string stamp(time_t ts,const char* fmt="%FT%TZ"){
 char b[32];tm t{};require(gmtime_r(&ts,&t)&&strftime(b,sizeof b,fmt,&t));return b;
}
string digest(const string&s){
 unsigned char bytes[32]; SHA256((const unsigned char*)s.data(),s.size(),bytes);
 ostringstream o;for(unsigned v:bytes)o<<hex<<setw(2)<<setfill('0')<<v;return o.str();
}
#ifdef ML07_HTTP_ENABLED
size_t append(char*p,size_t a,size_t b,void*v){
 auto&s=*static_cast<string*>(v);if(s.size()+a*b>16000000)return 0;
 s.append(p,a*b);return a*b;
}
string get(const string&url){
 string s;auto h=curl_easy_init();require(h);
 curl_easy_setopt(h,CURLOPT_URL,url.c_str());curl_easy_setopt(h,CURLOPT_TIMEOUT,20L);
 curl_easy_setopt(h,CURLOPT_WRITEFUNCTION,append);curl_easy_setopt(h,CURLOPT_WRITEDATA,&s);
 curl_easy_setopt(h,CURLOPT_ACCEPT_ENCODING,"");
 auto rc=curl_easy_perform(h);long status=0;
 curl_easy_getinfo(h,CURLINFO_RESPONSE_CODE,&status);curl_easy_cleanup(h);
 if(status==429||status==403||status==501)throw logic_error("rate/access limit; stop");
 if(rc||status!=200)throw runtime_error("HTTP "+to_string(status)+" curl "+to_string(rc));
 return s;
}
#else
string get(const string&) { throw logic_error("offline build"); }
#endif
J field(const string&s,string key){
 string token="var "+key+" = ";auto a=s.find(token);require(a!=string::npos);a+=token.size();
 auto b=s.find(';',a);require(b!=string::npos);return J::parse(s.begin()+a,s.begin()+b);
}
void put(fs::path path,const string&s){
 fs::create_directories(path.parent_path());auto tmp=path.string()+".tmp";
 ofstream f(tmp,ios::binary);f<<s;f.close();require(bool(f));fs::rename(tmp,path);
}
string read(fs::path p){ifstream f(p,ios::binary);require(bool(f));return string(istreambuf_iterator<char>(f),{});}
bool valid(string c){return c.size()==6&&c.find_first_not_of("0123456789")==string::npos;}
