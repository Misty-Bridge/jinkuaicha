#include "proof.hpp"
#include "jkc/price_evidence.hpp"
#include <openssl/sha.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <set>

namespace jkc::archive {
std::string sha256(std::string_view bytes) {
    unsigned char hash[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), hash);
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(64);
    for (auto b : hash) {
        result.push_back(hex[b >> 4]);
        result.push_back(hex[b & 15]);
    }
    return result;
}

namespace {
void require(bool ok) {
    if (!ok) throw std::invalid_argument("invalid closing evidence");
}
const std::string& str(const Json& v) { return v.get_ref<const std::string&>(); }
std::int64_t integer(const Json& v) {
    require(v.is_number_integer() && (!v.is_number_unsigned() ||
        v.get<std::uint64_t>() <= std::uint64_t(INT64_MAX)));
    return v.get<std::int64_t>();
}
double number(const Json& v, bool positive) {
    require(v.is_number());
    const double n = v.get<double>();
    require(std::isfinite(n) && (positive ? n > 0 : n == 0));
    return n;
}
double price(const Json& v) {
    if (!v.is_string()) return number(v, true);
    const auto& text = str(v);
    require(!text.empty() && text.front() != '.' && text.back() != '.' &&
            text.find_first_not_of("0123456789.") == std::string::npos);
    double result{};
    auto [end, ec] = std::from_chars(text.data(), text.data()+text.size(), result);
    require(ec == std::errc() && end == text.data()+text.size() &&
            std::isfinite(result) && result > 0);
    return result;
}
std::string market(const std::string& code) {
    require(code.size() == 6 && (code.front() == '5' || code.front() == '1') &&
            code.find_first_not_of("0123456789") == std::string::npos);
    return code[0] == '5' ? "SH" : "SZ";
}

int digits(std::string_view value) {
    int n = 0;
    for (char c : value) {
        require(c >= '0' && c <= '9');
        n = 10*n + c - '0';
    }
    return n;
}
// All evidence stamps carry an explicit Beijing offset. Reject ambiguous local times.
std::int64_t stamp(std::string_view text, const std::string& day, bool closing=false) {
    require(text.size() >= 25 && text.size() <= 35 && text.substr(0,10) == day &&
            (text[10]=='T' || text[10]==' ') && text[13]==':' && text[16]==':' &&
            text.substr(text.size()-6)=="+08:00");
    int hour=digits(text.substr(11,2)), min=digits(text.substr(14,2)), sec=digits(text.substr(17,2));
    require(hour>=15 && hour<=23 && min<60 && sec<60);
    std::int64_t nano=0;
    if (text.size()!=25) {
        require(text[19]=='.' && text.size()>26);
        auto frac=text.substr(20,text.size()-26);
        nano=digits(frac);
        for (std::size_t i=frac.size(); i<9; ++i) nano*=10;
    }
    const auto t=(hour*3600+min*60+sec)*1000000000LL+nano;
    require(!closing || t<=54600LL*1000000000LL);
    return t;
}
constexpr long long skew=30'000'000'000LL;
std::int64_t origin(const Json& v, const std::string& day, std::string_view source) {
    const auto& hash=str(v.at("sha256"));
    require(v.at("source")==source && hash.size()==64 &&
            hash.find_first_not_of("0123456789abcdef")==std::string::npos);
    return stamp(str(v.at("at")),day);
}
void check_quote(const Json& q, bool traded) {
    number(q.at("volume"),traded);
    number(q.at("realtime_amount"),traded);
    const auto p=number(q.at("realtime_price"),true);
    const auto prev=number(q.at("prev_close"),true);
    if (traded) {
        require(q.at("suspension_status")=="trading" && q.at("is_suspended")==false &&
                trade::priced(trade::inspect(q,true)));
    } else {
        require(p==prev && q.at("suspension_status")=="unknown" && q.at("is_suspended").is_null());
        for (auto key : {"open","high","low","turnover_rate","change_pct"})
            if (q.contains(key) && !q.at(key).is_null()) number(q.at(key),false);
    }
}
void history(const Json& record, const std::string& day, const Json& q) {
    origin(record,day,"tencent_kline");
    const auto& rows=record.at("rows");
    require(record.at("code")==q.at("code") && rows.is_array() && !rows.empty() && rows.size()<=10);
    std::string last;
    for (const auto& r:rows) {
        require(r.is_array() && r.size()==6);
        const auto& date=str(r[0]);
        parse_day(date);
        require(last<date && date<day);
        for (int i=1;i<=5;++i) number(r[i],true);
        require(r[4]<=r[1] && r[1]<=r[3] && r[4]<=r[2] && r[2]<=r[3]);
        last=date;
    }
    require(rows.back()[2]==q.at("prev_close"));
}
struct Observation {
    std::string name;
    Json volume;
    double amount;
};
std::string compact(const std::string& day) {
    return day.substr(0,4)+day.substr(5,2)+day.substr(8,2);
}
Observation official(const Json& record, const std::string& day, const Json& q, bool traded) {
    const bool sh=q.at("market")=="SH";
    auto collected=origin(record,day,sh?"sse":"szse");
    const auto& sample=record.at("sample");
    const auto& code=q.at("code");
    Json op,hi,lo,last,vol,amount;
    std::string name;
    if (sh) {
        require(sample.at("code")==code && std::to_string(integer(sample.at("date")))==compact(day));
        auto t=std::to_string(integer(sample.at("time")));
        require(t.size()==6 && stamp(day+"T"+t.substr(0,2)+":"+t.substr(2,2)+":"+t.substr(4,2)+"+08:00",day)<=collected+skew);
        const auto& s=sample.at("snap");
        require(s.is_array() && s.size()==9 && s[0]==code &&
                (s[2].is_null() || price(s[2])==q.at("prev_close")) && price(s[6])==q.at("realtime_price"));
        name=str(s[1]); op=s[3]; hi=s[4]; lo=s[5]; last=s[6]; vol=s[7]; amount=s[8];
    } else {
        const auto& s=sample.at("data");
        const auto& t=str(s.at("marketTime"));
        require(sample.at("code")=="0" && s.at("code")==code && t.size()==19 && t[10]==' ' &&
                sample.at("datetime")==t.substr(0,16) && price(s.at("close"))==q.at("prev_close") &&
                stamp(t+"+08:00",day)<=collected+skew);
        name=str(s.at("name")); op=s.at("open"); hi=s.at("high"); lo=s.at("low");
        last=s.at("now"); vol=s.at("volume"); amount=s.at("amount");
    }
    require(name.size()<=320 && name.find_first_not_of(" \r\n\t")!=std::string::npos);
    const auto a=number(amount,traded);
    if (traded || sh || !vol.is_null()) number(vol,traded);
    if (traded) {
        require(price(last)==q.at("realtime_price") && price(lo)<=price(last) &&
                price(last)<=price(hi) && price(lo)<=price(op) && price(op)<=price(hi));
    } else {
        for (auto v : {op,hi,lo}) if (sh || !v.is_null()) number(v,false);
        if (!sh && !last.is_null()) number(last,false);
    }
    return {name,vol,a};
}
void extra(const Json& v, const std::string& day, const Json& q, bool traded, const Observation& ob) {
    const auto collected=origin(v,day,"eastmoney");
    const auto& s=v.at("sample");
    require(s.at("f12")==q.at("code") && integer(s.at("f13"))==0 && s.at("f14")==ob.name &&
            std::to_string(integer(s.at("f297")))==compact(day));
    const auto begin=std::chrono::sys_days{parse_day(day)}.time_since_epoch().count()*86400LL-28800;
    const auto ts=integer(s.at("f124"));
    require(ts>=begin+54000 && ts<begin+86400 && (ts-begin)*1000000000LL<=collected+skew);
    number(s.at("f5"),traded); number(s.at("f6"),traded); number(s.at("f2"),traded);
    if (traded) {
        require(s.at("f5")==ob.volume && std::abs(s.at("f6").get<double>()-ob.amount)<=1 &&
                s.at("f2")==std::round(1000*number(q.at("realtime_price"),true)));
    }
}
} // namespace

bool valid_close(const Json& bundle, const std::string& day) {
    try {
        const auto& meta=bundle.at("meta");
        const auto& quotes=bundle.at("quotes");
        const auto expected=integer(meta.at("expected"));
        const auto traded=integer(meta.at("tradable_active"));
        const auto& batch=str(meta.at("batch_id"));
        require(!batch.empty() && batch.size()<=128 && meta.at("phase")=="closing" &&
                meta.at("trade_date")==day && quotes.is_object() && quotes.size()<=10000 &&
                integer(meta.at("count"))==static_cast<std::int64_t>(quotes.size()) &&
                expected>0 && expected<=10000 && traded>=0 && traded<=expected &&
                traded<=static_cast<std::int64_t>(quotes.size()) && traded*100>=expected*95);
        const auto source=stamp(str(meta.at("source_time")),day,true);
        return stamp(str(meta.at("oldest_time")),day,true)<=source &&
               source<=stamp(str(meta.at("generated_at")),day)+skew;
    } catch (const std::exception&) { return false; }
}

bool in_close(const Json& row, const Json& meta, const std::string& code) {
    try {
        const auto& day=str(meta.at("trade_date"));
        const auto t=stamp(str(row.at("timestamp")),day,true);
        return row.at("code")==code && row.at("market")==market(code) && row.at("trade_date")==day &&
            row.at("fetch_source")=="tencent" && row.at("batch_id")==meta.at("batch_id") &&
            stamp(str(meta.at("oldest_time")),day,true)<=t && t<=stamp(str(meta.at("source_time")),day,true)
            && t<=stamp(str(meta.at("generated_at")),day)+skew;
    } catch (const std::exception&) { return false; }
}

bool valid_proof(const Json& e, const Json& bundle, const std::string& code) {
    try {
        const auto& day=str(e.at("day"));
        const auto& meta=bundle.at("meta");
        const auto& control=e.at("control");
        const auto& ref=str(control.at("code"));
        require(valid_close(bundle,day) && integer(e.at("v"))==1 && e.at("code")==code &&
                e.at("batch_id")==meta.at("batch_id") && e.at("market")==market(code) &&
                ref!=code && market(code)==market(ref));
        for (const auto* entry : {&e,&control}) {
            const auto& name=str(entry->at("code"));
            const auto& q=bundle.at("quotes").at(name);
            require(in_close(q,meta,name));
            check_quote(q,entry==&control);
            Json fields=Json::object();
            for (auto k: {"code","market","trade_date","batch_id","timestamp","realtime_price",
                          "prev_close","volume","realtime_amount","suspension_status","is_suspended","fetch_source"})
                fields[k]=q.at(k);
            require(fields==entry->at("quote"));
        }
        const auto& q=e.at("quote");
        const auto& cq=control.at("quote");
        history(e.at("history"),day,q);
        const auto actual=official(e.at("official"),day,q,false);
        const auto comparison=official(control.at("official"),day,cq,true);
        if (actual.volume.is_null()) {
            require(market(code)=="SZ" && e.at("extra").at("sha256")==control.at("extra").at("sha256")
                    && e.at("extra").at("at")==control.at("extra").at("at"));
            extra(control.at("extra"),day,cq,true,comparison);
            extra(e.at("extra"),day,q,false,actual);
        } else require(e.at("extra").is_null() && control.at("extra").is_null());
        return true;
    } catch (const std::exception&) { return false; }
}

Json parse_legacy_evidence(const std::string& packet, const std::string& status,
                           const std::string& day) {
    if (packet.empty() || packet.size()>640*1024) return Json::object();
    try {
        auto body=Json::parse(packet);
        const auto hash=str(body.at("sha256"));
        body.erase("sha256");
        const auto checked=integer(body.at("verified")), candidates=integer(body.at("candidates"));
        require(integer(body.at("v"))==1 && body.at("day")==day &&
                checked>=0 && candidates>=checked && checked<=120 &&
                body.at("evidence").is_object() && body.at("evidence").size()==std::size_t(checked) &&
                status==(checked==candidates?"success":"partial"));
        // Python wrote the SHA over compact sorted JSON. Keep its number spellings.
        const std::string token=",\"sha256\":\""+hash+"\",\"stages\":";
        const auto pos=packet.rfind(token);
        require(pos!=std::string::npos && hash.size()==64);
        std::string original=packet;
        original.replace(pos,token.size(),",\"stages\":");
        require(sha256(original)==hash && Json::parse(original)==body);
        return body.at("evidence");
    } catch (const std::exception&) { return Json::object(); }
}
} // namespace jkc::archive
