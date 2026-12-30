#pragma once
#include <curl/curl.h>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace idx {
struct Download {
    std::string bytes;
    std::int64_t start_ms{},received_ms{};
};
// Historical readers only. No secret headers, cookies or redirected requests.
class HistoryClient {
    using Clock=std::chrono::steady_clock;
    Clock::time_point ready={};
    std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> handle{curl_easy_init(),curl_easy_cleanup};
    static size_t append(char* p,size_t a,size_t b,void* context){
        auto& out=*static_cast<std::string*>(context);
        if(!a||b>(8*1024*1024-out.size())/a)return 0;
        try{out.append(p,a*b);}catch(...){return 0;}
        return a*b;
    }
    static std::int64_t wall(){
        using namespace std::chrono;
        return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    }
public:
    Download get(const std::string& url){
        if(!handle||!url.starts_with("https://"))throw std::runtime_error("transport setup");
        if(ready>Clock::now())std::this_thread::sleep_until(ready);
        auto* h=handle.get();
        Download r;
        curl_easy_reset(h);
        auto set=[&](CURLoption opt,auto value){
            if(curl_easy_setopt(h,opt,value)!=CURLE_OK)throw std::runtime_error("history option");
        };
        set(CURLOPT_URL,url.c_str());
        set(CURLOPT_WRITEFUNCTION,append);
        set(CURLOPT_WRITEDATA,&r.bytes);
        set(CURLOPT_TIMEOUT_MS,45000L);
        set(CURLOPT_CONNECTTIMEOUT_MS,25000L);
        set(CURLOPT_FOLLOWLOCATION,0L);
        set(CURLOPT_USERAGENT,"JinKuaiCha/1.0 local-research");
        set(CURLOPT_SSL_VERIFYHOST,2L);
        set(CURLOPT_SSL_VERIFYPEER,1L);
        set(CURLOPT_NOSIGNAL,1L);
        r.start_ms=wall();
        auto rc=curl_easy_perform(h);
        r.received_ms=wall();
        ready=Clock::now()+std::chrono::milliseconds{1500};
        long status{};
        curl_easy_getinfo(h,CURLINFO_RESPONSE_CODE,&status);
        if(rc!=CURLE_OK||status!=200||r.bytes.empty()||r.received_ms<r.start_ms)
            throw std::runtime_error("history transport "+std::to_string(rc)+" HTTP "+std::to_string(status));
        auto first=r.bytes.find_first_not_of(" \t\r\n");
        if(first==r.bytes.npos||r.bytes[first]=='<')throw std::runtime_error("unexpected content");
        return r;
    }
};
}
