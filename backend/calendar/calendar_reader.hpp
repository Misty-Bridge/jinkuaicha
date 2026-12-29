#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <openssl/sha.h>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace jkc::calendar {
using Json=nlohmann::json;
using Day=std::chrono::sys_days;
using Millis=std::int64_t;
inline void require(bool ok,const char* why) {
    if (!ok) throw std::runtime_error(why);
}
inline std::string sha256(std::string_view bytes) {
    unsigned char sum[SHA256_DIGEST_LENGTH];
    require(SHA256(reinterpret_cast<const unsigned char*>(bytes.data()),bytes.size(),sum)!=nullptr,"digest");
    std::string result;
    for (auto b:sum) for(int v:{b>>4,b&15}) result+="0123456789abcdef"[v];
    return result;
}
inline bool digest(std::string_view s) {
    return s.size()==64 && s.find_first_not_of("0123456789abcdef")==s.npos &&
           s.find_first_not_of('0')!=s.npos;
}
inline std::string ymd(Day d) {
    auto v=std::chrono::year_month_day(d);
    auto two=[](unsigned i){return std::to_string(100+i).substr(1);};
    return std::to_string(int(v.year()))+"-"+two(unsigned(v.month()))+"-"+two(unsigned(v.day()));
}
inline Day as_day(int y,int m=1,int d=1) {
    auto value=std::chrono::year(y)/std::chrono::month(m)/std::chrono::day(d);
    require(y>=1900 && y<=2200 && m>=1 && m<=12 && d>=1 && d<=31 && value.ok(),"invalid_date");
    return Day(value);
}
inline Day local_day(Millis ms) {
    using namespace std::chrono;
    require(ms>=0 && ms<7'000'000'000'000LL,"invalid_clock");
    return floor<days>(sys_time<milliseconds>(milliseconds(ms))+hours(8));
}
inline int local_year(Millis ms) {
    return int(std::chrono::year_month_day(local_day(ms)).year());
}
inline std::string official_url(int y,bool shanghai) {
    if (y==2025)
        return shanghai?"https://www.sse.com.cn/disclosure/announcement/general/c/c_20241223_10767108.shtml":
                        "https://investor.szse.cn/disclosure/notice/general/t20241223_611283.html";
    if (y==2026)
        return shanghai?"https://www.sse.com.cn/disclosure/announcement/general/c/c_20251222_10802507.shtml":
                        "https://www.szse.cn/disclosure/notice/general/t20251222_618087.html";
    if (y==2027)
        return shanghai?"https://www.sse.com.cn/disclosure/dealinstruc/closed/c/c_20261224_10842072.shtml":
                        "https://www.szse.cn/disclosure/notice/general/t20261223_624535.html";
    require(y>=2028 && y<=2100,"unsupported_year");
    return shanghai?"https://www.sse.com.cn/disclosure/dealinstruc/closed/":
                    "https://www.szse.cn/English/services/trading/calendar/index.html";
}
inline Day annual_document_date(int y,bool shanghai) {
    if (y==2025) return as_day(2024,12,23);
    if (y==2026) return as_day(2025,12,22);
    require(y==2027,"unsupported_notice_year");
    return as_day(2026,12,shanghai?24:23);
}
inline std::string read_bytes(const std::filesystem::path& path,std::size_t limit) {
    require(std::filesystem::is_regular_file(std::filesystem::symlink_status(path)),"missing_calendar_file");
    std::ifstream input(path,std::ios::binary);
    require(bool(input),"missing_calendar_file");
    std::string body(limit+1,'\0');
    input.read(body.data(),std::streamsize(body.size()));
    require(input.eof() && !input.bad() && input.gcount()>0 &&
            std::size_t(input.gcount())<=limit,"calendar_size");
    body.resize(std::size_t(input.gcount()));
    return body;
}
inline Json canonical(std::string_view text) {
    require(!text.empty() && text.size()<=65536,"bad_json");
    auto doc=Json::parse(text,[](int depth,auto,auto&){require(depth<12,"json_depth");return true;});
    // Reject duplicate keys, trailing garbage and type coercions.
    if (text.ends_with('\n')) text.remove_suffix(1);
    require(doc.is_object() && doc.dump()==text,"noncanonical");
    return doc;
}
inline std::string compute_version(Json doc) {
    doc.erase("version");
    return sha256(doc.dump());
}
struct Calendar {
    int year{};
    std::string version;
    Millis verified_ms{};
    Json days;
    // This is a published schedule, not evidence that a trade actually occurred.
    std::optional<bool> session(std::string_view local_date) const {
        auto known=days.find(std::string(local_date));
        if (known==days.end() || !known->is_boolean()) return {};
        return known->get<bool>();
    }
};
inline Calendar verify(const Json& doc,int y,std::string_view pin,Millis as_of_ms) {
    using namespace std::chrono;
    require(digest(pin) && doc.at("version")==pin && compute_version(doc)==pin,"calendar_digest");
    require(y>=2025 && y<=2100 && doc.at("year").is_number_integer() && doc.at("year")==y &&
            doc.at("schema")=="cn.exchange.calendar.v1" && doc.at("timezone")=="Asia/Shanghai" &&
            doc.at("scope")=="schedule" && doc.at("verified_ms").is_number_integer() &&
            doc.at("usable_from_ms").is_number_integer(),"calendar_schema");
    auto verified=doc.at("verified_ms").get<Millis>();
    require(verified>0 && verified<=as_of_ms && doc.at("usable_from_ms")==verified,"not_available");
    auto start=as_day(y),end=as_day(y+1);
    const auto& days_map=doc.at("days");
    require(days_map.is_object() && days_map.size()==std::size_t((end-start).count()) &&
            doc.at("valid_from")==ymd(start) && doc.at("valid_until")==ymd(end-days{1}),"year_incomplete");
    int n=0;
    for (Day d=start;d<end;d+=days{1}) {
        const auto& open=days_map.at(ymd(d));
        require(open.is_boolean() && (!open.get<bool>() || weekday(d).iso_encoding()<=5),"invalid_day");
        n+=int(open.get<bool>());
    }
    require(n>=200 && n<=260 && doc.at("open_days")==n &&
            doc.at("closed_days")==int(days_map.size())-n,"year_count");
    const auto& sources=doc.at("sources");
    auto hash=sha256(days_map.dump());
    require(sources.is_object() && sources.size()==2 &&
            sources.at("sse").at("sha256")!=sources.at("szse").at("sha256"),"source_pair");
    for (bool sh:{true,false}) {
        const auto& s=sources.at(sh?"sse":"szse");
        require(s.at("url")==official_url(y,sh) && digest(s.at("sha256").get<std::string>()) &&
            s.at("calendar_sha256")==hash && s.at("fetched_ms").is_number_integer(),"source_identity");
        auto fetched=s.at("fetched_ms").get<Millis>();
        require(fetched<=verified && local_day(fetched)>=as_day(y-1,10),"source_time");
        const auto& pub=s.at("document_date");
        if (y<=2027) {
            auto date=annual_document_date(y,sh);
            require(pub==ymd(date) && local_day(fetched)>=date,"publication_date");
        } else require(pub.is_null(),"unverified_document_date");
    }
    return {y,std::string(pin),verified,days_map};
}
// Pin comes from an independently accepted manifest. A digest in the same
// untrusted file cannot by itself establish provenance or operating authority.
inline Calendar load(const std::filesystem::path& root,int y,std::string_view pin,Millis as_of_ms) {
    return verify(canonical(read_bytes(root/"calendar"/(std::to_string(y)+".json"),65536)),y,pin,as_of_ms);
}
} // namespace jkc::calendar
