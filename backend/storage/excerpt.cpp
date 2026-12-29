#include "archive_plan.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <sstream>

namespace jkc::archive {
namespace {
using Index=std::map<std::string,Json>;

void check(bool condition) {
    if (!condition) throw std::invalid_argument("unreviewed or inconsistent history excerpt");
}
const std::string& string(const Json& value) { return value.get_ref<const std::string&>(); }
bool digest(const std::string& s) {
    return s.size()==64 && s.find_first_not_of("0123456789abcdef")==std::string::npos;
}
bool identifier(const std::string& s) {
    return !s.empty() && s.size()<=80 &&
        s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._")==std::string::npos;
}
bool code_ok(const std::string& s) {
    return s.size()==6 && (s[0]=='5' || s[0]=='1') &&
        s.find_first_not_of("0123456789")==std::string::npos;
}
int digits(std::string_view v) {
    check(!v.empty() && v.size()<=9 && v.find_first_not_of("0123456789")==std::string_view::npos);
    int n=0;
    for (char c:v) n=10*n+(c-'0');
    return n;
}
struct Instant {
    std::string local;
    long long ms;
};
Instant instant(const Json& stamp,const std::string& day) {
    auto v=string(stamp);
    const bool utc=v.ends_with("Z");
    check(v.size()>=20 && v.size()<=35 && v.substr(0,10)==day && v[10]=='T' &&
          v[13]==':' && v[16]==':' && (utc || v.ends_with("+08:00")));
    const int h=digits(v.substr(11,2))+(utc?8:0);
    const int m=digits(v.substr(14,2)),s=digits(v.substr(17,2));
    check(h>=15 && h<24 && m<60 && s<60);
    const auto end=v.size()-(utc?1:6);
    check(end==19 || (end>20 && end<=29 && v[19]=='.'));
    int fraction=0;
    if (end>19) {
        auto part=v.substr(20,end-20);
        digits(part);
        fraction=digits((part+"000").substr(0,3));
    }
    if (utc) v=day+"T"+std::to_string(h)+v.substr(13,end-13)+"+08:00";
    return {v,((h*3600LL+m*60+s)*1000LL+fraction)};
}
Instant capture(const Json& row,const std::string& day,bool extra=false) {
    check(row.at("status")==200);
    auto request=instant(row.at(extra?"requestedAt":"requested"),day);
    auto answer=instant(row.at("at"),day);
    check(request.ms<=answer.ms && answer.ms-request.ms<=120000);
    const auto key=extra?"httpDate":"http_date";
    if (extra || row.contains(key)) {
        const auto& raw=string(row.at(key));
        std::istringstream in(raw);
        in.imbue(std::locale::classic());
        std::tm t{};
        in>>std::get_time(&t,"%a, %d %b %Y %H:%M:%S GMT");
        check(!in.fail() && raw.size()==29 && raw.ends_with(" GMT"));
        const auto stamp=timegm(&t);
        const auto epoch=std::chrono::sys_days{parse_day(day)}.time_since_epoch().count()*86400LL-28800;
        check(std::abs((stamp-epoch)*1000LL-answer.ms)<=30000);
    }
    return answer;
}
double parse_price(const Json& value) {
    if (value.is_number()) return value.get<double>();
    const auto& v=string(value);
    check(!v.empty() && v.size()<=32 && v.front()!='.' && v.back()!='.' &&
          v.find_first_not_of("0123456789.")==std::string::npos);
    double result=0;
    auto [end,err]=std::from_chars(v.data(),v.data()+v.size(),result);
    check(err==std::errc{} && end==v.data()+v.size() && std::isfinite(result));
    return result;
}
void check_raw(const Json& raw,const std::string& key,const Json& row) {
    check(digest(string(raw.at(key))) && row.at("sha256")==raw.at(key));
}
Json history(const Json& row,const std::string& day) {
    const auto& code=string(row.at("code"));
    const auto& source=row.at("rows");
    check(row.at("source")=="tencent_kline" && row.at("unit")=="lots/price_CNY" &&
          string(row.at("symbol"))==((code[0]=='5'?"sh":"sz")+code) &&
          row.at("has_target")==false && row.at("prev_matches")==true &&
          source.is_array() && !source.empty() && source.size()<=10 &&
          row.at("count").is_number_integer() && row.at("count")>=source.size() &&
          row.at("last")==source.back().at(0));
    Json rows=Json::array();
    for (const auto& point:source) {
        check(point.is_array() && point.size()==6);
        Json checked=Json::array({point.at(0)});
        for (std::size_t i=1;i<point.size();++i) checked.push_back(parse_price(point[i]));
        rows.push_back(std::move(checked));
    }
    return {{"source","tencent_kline"},{"code",code},{"at",capture(row,day).local},
            {"sha256",row.at("sha256")},{"rows",std::move(rows)}};
}
Json official(const Json& r,const std::string& day,bool control) {
    const auto& sample=r.at("sample");
    auto ts=instant(r.at("source_time"),day);
    auto collected=capture(r,day);
    check(ts.ms<=collected.ms+30000 && r.at("control")==control);
    // A historical collector once rejected a valid positive SZ control due to
    // field order. Never trust its boolean: recheck all named fields below and
    // with valid_proof on both target and control.
    check(control || r.at("accepted")==true);
    if (r.at("source")=="sse") {
        const auto hhmmss=std::to_string(sample.at("time").get<int>());
        check(hhmmss.size()==6 && ts.local==day+"T"+hhmmss.substr(0,2)+":"+
              hhmmss.substr(2,2)+":"+hhmmss.substr(4,2)+"+08:00");
    } else {
        check(r.at("source")=="szse");
        auto t=string(sample.at("data").at("marketTime"));
        check(t.size()==19 && t[10]==' ');
        t[10]='T';
        check(ts.local==t+"+08:00");
    }
    return {{"source",r.at("source")},{"sha256",r.at("sha256")},{"at",collected.local},
            {"sample",sample},{"source_time",ts.local}};
}
Json copy_quote(const Json& close,const std::string& code) {
    Json result=Json::object();
    const auto& quote=close.at("quotes").at(code);
    for (const auto* key:{"code","market","trade_date","batch_id","timestamp","realtime_price",
                          "prev_close","volume","realtime_amount","suspension_status","is_suspended","fetch_source"})
        result[key]=quote.at(key);
    return result;
}

struct Sources {
    Index officials,history,extra;
    std::map<std::string,std::string> control;
    Json provenance=Json::object();

    Sources(const Json& files,const Json& registered,const std::string& day) {
        check(files.is_object() && files.size()==registered.size() && files.contains("official") &&
              (files.contains("history1") || files.contains("history2")));
        for (const auto& [name,entry]:registered.items()) {
            check(name=="official" || name=="history1" || name=="history2" || name=="extra");
            const auto& bytes=string(files.at(name));
            const auto& collector=string(entry.at("collector"));
            check(bytes.size()<=2*1024*1024 && string(entry.at("sha256"))==sha256(bytes) &&
                  identifier(collector) && collector.find_first_of("0123456789")!=std::string::npos);
            provenance[name]={{"sha256",entry.at("sha256")},{"collector",collector}};
            auto file=Json::parse(bytes);
            const auto& raw=entry.at("raw");
            check(raw.is_object() && !raw.empty());
            if (name=="extra") {
                check(raw.size()==1);
                check_raw(raw,"all",file);
                const auto at=capture(file,day,true).local;
                const auto& data=file.at("sample");
                check(data.is_array() && data.size()<=128 && !data.empty());
                for (const auto& sample:data) {
                    const auto& code=string(sample.at("f12"));
                    check(code_ok(code) && extra.emplace(code,Json{
                        {"source","eastmoney"},{"sha256",file.at("sha256")},{"at",at},{"sample",sample}}).second);
                }
                continue;
            }
            check(file.is_array() && file.size()<=128 && file.size()==raw.size());
            for (const auto& row:file) {
                const auto& code=string(row.at("code"));
                check(code_ok(code));
                check_raw(raw,code,row);
                if (name=="official") {
                    check(officials.emplace(code,row).second);
                    if (row.at("control")==true)
                        check(control.emplace(string(row.at("source")),code).second);
                } else check(history.emplace(code,row).second);
            }
        }
    }
};
} // namespace

void add_reviewed(Connection& db,const Json& packet,Plan& p,Json& proofs) {
    auto enabled=std::getenv("JKC_REVIEWED_EXCERPT");
    check(enabled && std::string_view(enabled)=="1" &&
          (p.day=="2026-12-28" || p.day=="2026-12-29") && valid_close(p.close,p.day));
    const auto& id=string(packet.at("release_id"));
    const auto& batch=string(p.close.at("meta").at("batch_id"));
    check(identifier(id) && packet.size()==2);
    auto release=db.exec(R"SQL(
        SELECT manifest FROM jkc_archive_excerpt_release WHERE release_id=$1 AND day=$2 AND batch_id=$3
        AND NOT has_table_privilege(current_user,'jkc_archive_excerpt_release','INSERT,UPDATE,DELETE,TRUNCATE')
    )SQL",{id,p.day,batch});
    check(release.size()==1);
    const auto manifest=release.json(0,"manifest");
    const auto& codes=manifest.at("codes");
    check(codes.is_array() && !codes.empty() && codes.size()<=120);
    const Sources sources(packet.at("files"),manifest.at("files"),p.day);
    p.reviewed={{"release_id",id},{"batch_id",batch},{"manifest_digest",sha256(manifest.dump())},
        {"files",sources.provenance},{"evidence_grade","reviewed_excerpt"},{"outcomes",Json::object()}};
    auto prior=db.exec(R"SQL(
        WITH recent AS (
            SELECT trade_date FROM trade_calendar WHERE is_trading AND trade_date<$1
            ORDER BY trade_date DESC LIMIT 5
        )
        SELECT DISTINCT ON(k.code) k.code,k.trade_date,k.close,k.volume,k.data_source
        FROM fund_daily k JOIN recent USING(trade_date)
        WHERE k.code IN (SELECT jsonb_array_elements_text($2::jsonb)) AND k.close>0
          AND k.close<'Infinity'::numeric AND (k.volume>0 OR (k.volume IS NULL AND
          k.data_source IS DISTINCT FROM 'qt_close'))
          AND lower(btrim(coalesce(k.data_source,''))) !~
              '(^fallback$|qfq|hfq|前复权|后复权|^复权$|(^|[^a-z])adjusted([^a-z]|$))'
        ORDER BY k.code,k.trade_date DESC
    )SQL",{p.day,codes.dump()});
    std::map<std::string,std::size_t> previous;
    for (std::size_t i=0;i<prior.size();++i) previous.emplace(prior.get(i,"code"),i);
    auto& outcomes=p.reviewed["outcomes"];
    for (const auto& item:codes) {
        const auto& code=string(item);
        check(code_ok(code) && !outcomes.contains(code));
        if (proofs.contains(code)) {
            outcomes[code]="existing_evidence";
            continue;
        }
        const char* stage="closing_quote";
        try {
            auto quote=copy_quote(p.close,code);
            const bool sh=code[0]=='5';
            const auto& reference=sources.control.at(sh?"sse":"szse");
            auto control=copy_quote(p.close,reference);
            stage="official";
            auto target=official(sources.officials.at(code),p.day,false);
            auto positive=official(sources.officials.at(reference),p.day,true);
            stage="history";
            auto records=history(sources.history.at(code),p.day);
            stage="prior_trade";
            const auto row=previous.at(code);
            const auto& last=records.at("rows").back();
            check(prior.get(row,"trade_date")==string(last.at(0)) && parse_price(prior.get(row,"close"))==parse_price(last.at(2)));
            if (prior.maybe(row,"volume") && prior.maybe(row,"data_source")=="tencent_kline")
                check(parse_price(prior.get(row,"volume"))==parse_price(last.at(5)));
            Json extra,extra_control;
            if (!sh && target.at("sample").at("data").at("volume").is_null()) {
                stage="supplement";
                extra=sources.extra.at(code);
                extra_control=sources.extra.at(reference);
            }
            Json proof={{"v",1},{"day",p.day},{"code",code},{"market",sh?"SH":"SZ"},
                {"batch_id",batch},{"quote",quote},{"history",records},{"official",target},{"extra",extra},
                {"control",{{"code",reference},{"quote",control},{"official",positive},{"extra",extra_control}}},
                {"evidence_grade","reviewed_excerpt"},{"release_id",id}};
            stage="cross_check";
            check(valid_proof(proof,p.close,code));
            proofs[code]=std::move(proof);
            outcomes[code]="evidence_verified";
        } catch (const std::exception&) {
            outcomes[code]=std::string("rejected_")+stage;
        }
    }
}
} // namespace jkc::archive
