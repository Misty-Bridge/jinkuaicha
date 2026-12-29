#include "http.hpp"
#include "calendar_reader.hpp"
#include <chrono>
#include <curl/curl.h>
#include <memory>
#include <stdexcept>

namespace jkc::calendar {
namespace {
constexpr std::size_t max_document=512*1024;
size_t write(char* bytes,size_t size,size_t count,void* opaque) {
    auto& s=*static_cast<std::string*>(opaque);
    if (!size || count>(max_document-s.size())/size) return 0;
    try {s.append(bytes,size*count);} catch(...) {return 0;}
    return size*count;
}
}
std::int64_t clock_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}
Raw request(int year,bool shanghai) {
    static const auto init=curl_global_init(CURL_GLOBAL_DEFAULT);
    if (init!=CURLE_OK) throw std::runtime_error("curl_init");
    Raw r{official_url(year,shanghai),{},0};
    auto handle=std::unique_ptr<CURL,decltype(&curl_easy_cleanup)>(curl_easy_init(),curl_easy_cleanup);
    if (!handle) throw std::runtime_error("curl_init");
    auto set=[&](auto option,auto value) {
        if (curl_easy_setopt(handle.get(),option,value)!=CURLE_OK) throw std::runtime_error("curl_setting");
    };
    set(CURLOPT_URL,r.url.c_str());
    set(CURLOPT_USERAGENT,"JKC/1.0 TradingCalendar/1.0");
    set(CURLOPT_PROXY,"");
    set(CURLOPT_FOLLOWLOCATION,0L);
    set(CURLOPT_SSL_VERIFYPEER,1L);
    set(CURLOPT_SSL_VERIFYHOST,2L);
    set(CURLOPT_NOSIGNAL,1L);
    set(CURLOPT_CONNECTTIMEOUT_MS,4500L);
    set(CURLOPT_TIMEOUT_MS,15000L);
    set(CURLOPT_MAXFILESIZE_LARGE,curl_off_t(max_document));
    set(CURLOPT_WRITEFUNCTION,write);
    set(CURLOPT_WRITEDATA,&r.body);
    auto result=curl_easy_perform(handle.get());
    r.fetched_ms=clock_ms();
    long status=0;
    char* type=nullptr;
    if (result!=CURLE_OK || curl_easy_getinfo(handle.get(),CURLINFO_RESPONSE_CODE,&status)!=CURLE_OK)
        throw std::runtime_error("exchange_transport");
    if (status!=200) throw std::runtime_error("exchange_http_"+std::to_string(status));
    if (curl_easy_getinfo(handle.get(),CURLINFO_CONTENT_TYPE,&type)!=CURLE_OK || !type ||
        !std::string_view(type).starts_with("text/html") || r.body.size()<500 ||
        r.body.find('\0')!=std::string::npos) throw std::runtime_error("exchange_content");
    return r;
}
}
