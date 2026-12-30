#include <curl/curl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <regex>
using namespace std;
namespace fs=filesystem;
size_t append(char*p,size_t a,size_t b,void*s){
 if(a*b>8000000-static_cast<string*>(s)->size())return 0;
 static_cast<string*>(s)->append(p,a*b);return a*b;
}
int main(int argc,char**v){
 if(argc!=4)return 1;
 string start=v[1],end=v[2],g,id;
 for(auto d:{start,end})if(!regex_match(d,regex("[0-9]{4}-[0-9]{2}-[0-9]{2}")))return 2;
 ifstream pool(v[3]); if(!pool)return 3;
 fs::create_directories("raw");
 auto c=curl_easy_init();if(!c)return 4;
 curl_easy_setopt(c,CURLOPT_WRITEFUNCTION,append);
 curl_easy_setopt(c,CURLOPT_HTTP_VERSION,CURL_HTTP_VERSION_1_1); curl_easy_setopt(c,CURLOPT_TIMEOUT,15L);
 while(pool>>g>>id){
 if(!regex_match(id,regex("[A-Za-z0-9.]+")))return 5;
 string path="raw/"+id+"_"+start+"_"+end;
 if(fs::exists(path))continue;
 string url="https://web.ifzq.gtimg.cn/appstock/app/fqkline/get?param="+id+",day,"+start+","+end+",640,";
 if(g=="fx"||g=="fred")url="https://fred.stlouisfed.org/graph/fredgraph.csv?id="+id;
 string body;
 curl_easy_setopt(c,CURLOPT_URL,url.c_str());
 curl_easy_setopt(c,CURLOPT_WRITEDATA,&body);
 auto status=curl_easy_perform(c);long http=0;
 curl_easy_getinfo(c,CURLINFO_RESPONSE_CODE,&http);
 cout<<time(nullptr)<<" "<<url<<" "<<status<<" "<<http<<" "<<body.size()<<endl;
 if(http==429||http==403||http>=500||body.starts_with("<"))return 7;
 if(status||http!=200||body.empty())return 8; else{
 ofstream f(path+".tmp",ios::binary); f<<body;f.close();if(!f)return 6;fs::rename(path+".tmp",path);}
 this_thread::sleep_for(chrono::seconds(1));
 }
 curl_easy_cleanup(c);
}
