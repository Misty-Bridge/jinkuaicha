#include "jkc/ingest/source.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <curl/curl.h>
#include <memory>
#include <set>
#include <thread>

namespace jkc::ingest {
namespace {
using View=std::string_view;
constexpr std::array<View,4> families{"tencent","eastmoney","sse","szse"};
std::size_t vendor(Feed f) {
    switch(f) {
        case Feed::quote: case Feed::probe: case Feed::assets:
        case Feed::history: case Feed::adjusted_history: return 0;
        case Feed::scan_sh: case Feed::scan_sh_alt: case Feed::history_fallback:
        case Feed::nav: case Feed::basic: case Feed::fee: case Feed::holdings:
        case Feed::verify_extra: case Feed::verify_extra_alt: return 1;
        case Feed::verify_sh: return 2;
        case Feed::scan_sz: case Feed::verify_sz: return 3;
    }
    throw FeedError("unknown_feed");
}
bool advance_limit(std::atomic<Second>& slot,Second value) {
    auto prior=slot.load();
    while (prior<value)
        if (slot.compare_exchange_weak(prior,value)) return true;
    return false;
}
struct Response {
    std::size_t limit;
    std::string bytes;
};

std::size_t append(char* data, std::size_t size, std::size_t count, void* user) noexcept {
    auto& r = *static_cast<Response*>(user);
    if (size==0 || count > (r.limit-r.bytes.size())/size) return 0;
    try {
        r.bytes.append(data,size*count);
        return size*count;
    } catch (...) {return 0;}
}

std::pair<std::string,std::string> request(Feed feed, const std::string& key) {
    using enum Feed;
    const std::string f10="https://fundf10.eastmoney.com/";
    if (key.empty() || key.size()>4096 ||
        key.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.,")!=View::npos)
        throw FeedError("invalid_query");
    switch (feed) {
    case basic: return {f10+"jbgk_"+key+".html",f10};
    case fee: return {f10+"jjfl_"+key+".html",f10};
    case holdings: return {f10+"FundArchivesDatas.aspx?type=jjcc&code="+key+"&topline=10",f10};
    case nav: return {"https://api.fund.eastmoney.com/f10/lsjz?fundCode="+key+"&pageIndex=1&pageSize=5",f10};
    case quote:
    case assets:
    case probe: return {"https://qt.gtimg.cn/q="+key,"https://qt.gtimg.cn/"};
    case history:
    case adjusted_history:
        return {"https://web.ifzq.gtimg.cn/appstock/app/fqkline/get?param="+key+",day,,,365,"+
                (feed==history ? "" : "qfq"),"https://gu.qq.com/"};
    case history_fallback:
        return {"https://push2his.eastmoney.com/api/qt/stock/kline/get?secid="+key
             +"&klt=101&fqt=0&end=20500101&lmt=10&fields1=f1,f2,f3,f4,f5,f6"
              "&fields2=f51,f52,f53,f54,f55,f56,f57,f58,f59,f60,f61","https://quote.eastmoney.com/"};
    case scan_sz: return {"https://www.szse.cn/api/report/ShowReport/data?SHOWTYPE=JSON"
                          "&CATALOGID=1105&TABKEY=tab1&PAGENO="+key+"&PAGESIZE=100","https://www.szse.cn/"};
    case scan_sh:
    case scan_sh_alt:
        return {std::string("https://")+(feed==scan_sh ? "push2delay." : "push2.")+
            "eastmoney.com/api/qt/clist/get?pn="+key+
            "&pz=100&po=0&np=1&fltt=2&invt=2&fid=f12&fs=m:1+t:9&fields=f12,f14","https://quote.eastmoney.com/"};
    case verify_sh:
        return {"https://yunhq.sse.com.cn:32042/v1/sh1/snap/"+key+
                "?select=code,name,prevclose,open,high,low,last,volume,amount","https://www.sse.com.cn/"};
    case verify_sz:
        return {"https://www.szse.cn/api/market/ssjjhq/getTimeData?marketId=1&code="+key,"https://www.szse.cn/"};
    case verify_extra:
    case verify_extra_alt:
        return {std::string("https://")+(feed==verify_extra?"push2.":"push2delay.")+
            "eastmoney.com/api/qt/ulist.np/get?secids="+key+
            "&fields=f12,f13,f14,f2,f5,f6,f124,f297","https://quote.eastmoney.com/"};
    }
    throw FeedError("unknown_feed");
}
}

bool Source::blocked(Feed f,Second now) const {
    return until_.at(vendor(f)).load()>now;
}
void Source::resume_limits(Pool& pool,Second now) {
    auto db=pool.acquire();
    auto rows=db.exec("SELECT family,ceil(extract(epoch FROM until_at))::bigint until FROM jkc_ingest_pause "
                      "WHERE until_at>to_timestamp($1::bigint)",{std::to_string(now)});
    for (std::size_t i=0;i<rows.size();++i) {
        auto it=std::find(families.begin(),families.end(),rows.get(i,"family"));
        if (it==families.end()) throw FeedError("unknown_feed");
        advance_limit(until_.at(it-families.begin()),std::stoll(rows.get(i,"until")));
    }
}
void Source::refuse(Pool& pool,Feed f,Second now,Second interval,const Job& job) {
    auto n=vendor(f);
    // Stop callers in this process before waiting for a database connection.
    auto deadline=now+std::clamp<Second>(interval,3600,366LL*86400*10);
    if (!advance_limit(until_.at(n),deadline)) return;
    auto db=pool.acquire();
    Transaction tx(db);
    writer_fence(db,job.writer_epoch,job.archive_enabled);
    db.exec(R"(
        INSERT INTO jkc_ingest_pause(family,until_at,observed_at)
        VALUES($1,to_timestamp($2::bigint),to_timestamp($3::bigint))
        ON CONFLICT(family) DO UPDATE SET until_at=excluded.until_at,observed_at=excluded.observed_at
           WHERE jkc_ingest_pause.until_at<excluded.until_at
    )",{std::string(families.at(n)),std::to_string(deadline),std::to_string(now)});
    writer_fence(db,job.writer_epoch,job.archive_enabled);
    tx.commit();
}

PublicSource::PublicSource() {
    if (curl_global_init(CURL_GLOBAL_DEFAULT)!=CURLE_OK) throw FeedError("curl_init");
}
PublicSource::~PublicSource() { curl_global_cleanup(); }
void PublicSource::pause(int ms) {
    if (ms>0) std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}
std::string PublicSource::get(Feed feed, View key, int timeout_ms) {
    auto [url,ref]=request(feed,std::string(key));
    const bool proof = feed==Feed::verify_sh || feed==Feed::verify_sz ||
                       feed==Feed::verify_extra || feed==Feed::verify_extra_alt;
    Response response{proof ? 256u*1024 : 4u*1024*1024,{}};
    // A worker thread can reuse its own TLS sessions. Never share a handle across threads.
    thread_local std::unique_ptr<CURL,decltype(&curl_easy_cleanup)> holder(curl_easy_init(),curl_easy_cleanup);
    auto* curl=holder.get();
    if (!curl || timeout_ms<1 || timeout_ms>30000) throw FeedError("invalid_timeout");
    curl_easy_reset(curl);
    auto set=[&](CURLoption key,auto value) {
        if (curl_easy_setopt(curl,key,value)!=CURLE_OK) throw FeedError("curl_option");
    };
    set(CURLOPT_URL,url.c_str());
    set(CURLOPT_REFERER,ref.c_str());
    set(CURLOPT_USERAGENT,"JinKuaiCha/1.0 public-market-reader");
    set(CURLOPT_WRITEFUNCTION,append);
    set(CURLOPT_WRITEDATA,&response);
    set(CURLOPT_TIMEOUT_MS,static_cast<long>(timeout_ms));
    set(CURLOPT_CONNECTTIMEOUT_MS,static_cast<long>(std::min(timeout_ms,4000)));
    set(CURLOPT_NOSIGNAL,1L);
    set(CURLOPT_FOLLOWLOCATION,0L);
    set(CURLOPT_SSL_VERIFYPEER,1L);
    set(CURLOPT_SSL_VERIFYHOST,2L);
    set(CURLOPT_ACCEPT_ENCODING,"");
    auto rc=curl_easy_perform(curl);
    long http=0;
    curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&http);
    curl_off_t later=0;
    curl_easy_getinfo(curl,CURLINFO_RETRY_AFTER,&later);
    if (http==401 || http==403 || http==407 || http==429 || http==451 || (http==503 && later>0))
        throw FeedError("source_paused",std::max<Second>(later,(http==429 || http==503)?3600:86400));
    if (rc==CURLE_OPERATION_TIMEDOUT) throw FeedError("timeout");
    if (rc!=CURLE_OK) throw FeedError("transport");
    if (http!=200) throw FeedError("http_status");
    if (proof) {
        char* type=nullptr;
        curl_easy_getinfo(curl,CURLINFO_CONTENT_TYPE,&type);
        if (!type || !View(type).starts_with("application/json")) throw FeedError("non_json");
    }
    if (response.bytes.empty()) throw FeedError("empty_response");
    return std::move(response.bytes);
}

std::string Context::fetch(const Job& job, Feed feed, View key, int timeout_ms) const {
    auto remaining=job.deadline-now();
    if (remaining<=0 || stopping()) throw FeedError("deadline");
    if (!may_receive()) throw FeedError("stopping");
    if (source.blocked(feed,now())) throw FeedError("source_paused");
    std::string raw;
    try {
        raw=source.get(feed,key,std::min(timeout_ms,int(std::min<Second>(remaining,30)*1000)));
    } catch (const FeedError& e) {
        if (View(e.what())=="source_paused") source.refuse(pool,feed,now(),e.retry_after,job);
        throw;
    }
    if (now()>=job.deadline || stopping()) throw FeedError("deadline");
    return raw;
}
void Context::heartbeat(const Job& j) const {
    if (stopping()) throw FeedError("stopping");
    auto db=pool.acquire();
    Transaction tx(db);
    fence(db,j,now());
    tx.commit();
}
Json strict_json(View bytes) {
    if (bytes.empty() || bytes.size()>4*1024*1024) throw FeedError("size");
    std::vector<std::set<std::string>> seen;
    auto cb=[&](int depth,Json::parse_event_t event,Json& value) {
        if (depth>48) throw FeedError("depth");
        if (event==Json::parse_event_t::object_start) seen.emplace_back();
        if (event==Json::parse_event_t::key &&
            (seen.empty() || !seen.back().insert(value.get<std::string>()).second))
            throw FeedError("duplicate_field");
        if (event==Json::parse_event_t::object_end) seen.pop_back();
        return true;
    };
    try { return Json::parse(bytes,cb); }
    catch(const Json::exception&) { throw FeedError("invalid_json"); }
}
std::optional<double> decimal(View raw) {
    if (raw.empty() || raw.size()>48) return {};
    if (raw.front()=='+') raw.remove_prefix(1);
    if (raw.empty() || raw.find_first_not_of("0123456789-.")!=View::npos) return {};
    double value{};
    auto [end,ec]=std::from_chars(raw.data(),raw.data()+raw.size(),value,std::chars_format::fixed);
    if (ec!=std::errc{} || end!=raw.data()+raw.size() || !std::isfinite(value)) return {};
    return value;
}
std::optional<double> numeric(const Json& v) {
    if (v.is_number()) {
        auto n=v.get<double>();
        if (std::isfinite(n)) return n;
    }
    return v.is_string() ? decimal(v.get_ref<const std::string&>()) : std::nullopt;
}
std::string fixed_decimal(View text,int precision,int scale) {
    if (text.size()>48 || text.empty() || precision<scale || scale<0 ||
        text.find_first_not_of("0123456789.")!=View::npos) throw FeedError("precision");
    auto dot=text.find('.');
    auto whole=text.substr(0,dot);
    auto fraction=dot==View::npos ? View{} : text.substr(dot+1);
    if (whole.empty() || (dot!=View::npos && fraction.empty()) || fraction.find('.')!=View::npos)
        throw FeedError("precision");
    while (whole.size()>1 && whole.front()=='0') whole.remove_prefix(1);
    while (!fraction.empty() && fraction.back()=='0') fraction.remove_suffix(1);
    if (whole.size()>std::size_t(precision-scale) || fraction.size()>std::size_t(scale))
        throw FeedError("precision");
    return std::string(whole)+(fraction.empty() ? "" : "."+std::string(fraction));
}
std::string status(View raw,View direction) {
    auto s=plain_text(raw);
    std::erase_if(s,[](char c){return c==' ' || c=='\r' || c=='\t' || c=='\n';});
    for (auto p:{"暂停大额","限大额","限制大额","限额","限购","限量","大额暂停","大额限制"})
        if (s.find(p)!=View::npos) return "restricted";
    for (auto p:{"暂停","停止","封闭","不开放","关闭"})
        if (s.find(p)!=View::npos) return "suspended";
    if (s=="正常" || s=="开放" || s=="开放申赎" || s=="可"+std::string(direction)
        || s=="正常"+std::string(direction) || s=="开放"+std::string(direction)) return "open";
    return "unknown";
}
std::vector<View> split(View text,char delimiter) {
    std::vector<View> parts;
    while (true) {
        auto i=text.find(delimiter);
        parts.push_back(text.substr(0,i));
        if (i==View::npos) return parts;
        text.remove_prefix(i+1);
    }
}
std::string market_symbol(View code) {
    return (fund_market(code)=="SH"?"sh":"sz")+std::string(code);
}
} // namespace jkc::ingest
