#include "fx.hpp"
#include <curl/curl.h>
#include <memory>
#include <iostream>
#include <algorithm>
namespace idx::delivery::fed {
static size_t body(char* p,size_t n,size_t m,void* target){
    auto& out=*static_cast<std::string*>(target);
    if(!n||m>(1024*1024-out.size())/n)return 0;
    try{out.append(p,n*m);}catch(...){return 0;}
    return n*m;
}
Reply online(){
    std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> client(curl_easy_init(),curl_easy_cleanup);
    require(bool(client),"transport");
    auto* h=client.get();
    auto set=[h](CURLoption key,auto value){require(!curl_easy_setopt(h,key,value),"curl");};
    Reply r;
    set(CURLOPT_URL,url);
    set(CURLOPT_WRITEFUNCTION,body);
    set(CURLOPT_WRITEDATA,&r.bytes);
    set(CURLOPT_TIMEOUT_MS,45000L);
    set(CURLOPT_CONNECTTIMEOUT_MS,25000L);
    set(CURLOPT_FOLLOWLOCATION,0L);
    set(CURLOPT_SSL_VERIFYHOST,2L);
    set(CURLOPT_SSL_VERIFYPEER,1L);
    set(CURLOPT_NOSIGNAL,1L);
    set(CURLOPT_USERAGENT,"JinKuaiCha/1.0 H10 weekly reference");
    const auto rc=curl_easy_perform(h);
    long response=0;curl_off_t retry=0;
    curl_easy_getinfo(h,CURLINFO_RESPONSE_CODE,&response);
    curl_easy_getinfo(h,CURLINFO_RETRY_AFTER,&retry);
    r.retry_after_ms=std::clamp<curl_off_t>(retry,0,365LL*86400)*1000;
    r.status=response;r.transport_code=int(rc);
    if(rc||response!=200){r.bytes.clear();if(response==200)r.status=0;}
    return r;
}
}
int main(int argc,char** argv){
    using namespace idx::delivery;
    if(argc!=3||(std::string_view(argv[1])!="update"&&std::string_view(argv[1])!="read")){
        std::cerr<<"index-h10 update|read ROOT\n";return 2;
    }
    try{
        auto result=fed::run(argv[2],std::string_view(argv[1])=="update",fed::online,now);
        std::cout<<compact(result);
        return result.at("status")=="ready"?0:3;
    }catch(const std::exception&){
        std::cerr<<"index-h10 source or storage unavailable\n";return 2;
    }
}
