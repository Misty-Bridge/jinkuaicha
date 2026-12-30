#pragma once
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
