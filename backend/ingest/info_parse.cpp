#include "jkc/ingest/info.hpp"
#include <algorithm>
#include <cmath>
#include <regex>
#include <set>

namespace jkc::ingest {
namespace {
using View=std::string_view;
std::string compact(std::string s) {
    std::erase_if(s,[](unsigned char c){return c==' ' || c=='\t' || c=='\n' || c=='\r';});
    return s;
}
std::optional<double> unambiguous_rate(const std::string& html, const std::string& label,Json& schedule) {
    auto title=html.find(label);
    if (title==View::npos) return {};
    auto start=html.find("<tbody",title+label.size());
    if (start==View::npos || start-title>8192) return {};
    for (auto other : {"申购费率","赎回费率"})
        if (other!=label && html.find(other,title+label.size())<start) return {};
    auto end=html.find("</tbody>",start);
    if (end==View::npos || end-start>65536) return {};
    auto body=html.substr(start,end-start);
    for (auto tag : {"strike","del"}) {
        auto prefix="<"+std::string(tag), suffix="</"+std::string(tag)+">";
        while ((start=body.find(prefix))!=View::npos) {
            auto close=body.find(suffix,start+prefix.size());
            if (close==View::npos) return {};
            body.erase(start,close+suffix.size()-start);
        }
    }
    auto parsed=tables("<table>"+body+"</tbody></table>");
    if (parsed.size()!=1 || parsed.front().empty() || parsed.front().size()>32) return {};
    Json tiers=Json::array();
    std::set<double> distinct;
    bool flat=false;
    for (auto& row:parsed.front()) {
        if (row.empty() || row.size()>3) return {};
        auto charge=compact(row.back());
        while (charge.starts_with("|")) charge.erase(0,1);
        auto condition=row.size()>1?compact(row.front()):"";
        if (condition.size()>192 || charge.size()>40 || charge.empty()) return {};
        Json tier{{"condition",condition}};
        if (charge.ends_with('%')) {
            charge.pop_back();
            auto rate=decimal(charge);
            if (!rate || *rate<0 || *rate>100) return {};
            try { fixed_decimal(charge,7,4); } catch(const FeedError&) { return {}; }
            distinct.insert(*rate);
            tier["percent"]=*rate;
        } else if (charge.starts_with("每笔") && charge.ends_with("元")) {
            const auto prefix=View("每笔").size(),suffix=View("元").size();
            auto amount=decimal(View(charge).substr(prefix,charge.size()-prefix-suffix));
            if (!amount || *amount<0 || *amount>=1e14) return {};
            tier["per_order_cny"]=*amount;
            flat=true;
        } else return {};
        tiers.push_back(std::move(tier));
    }
    schedule=std::move(tiers);
    if (flat || distinct.size()!=1) return {};
    return *distinct.begin();
}

std::optional<double> limit(std::string raw) {
    if (raw.size()>64) return {};
    static const std::regex pattern(R"(^([0-9]{1,3}(,[0-9]{3})+|[0-9]+)(\.[0-9]{1,2})?(万|亿)?(元)?$)");
    std::smatch m;
    if (!std::regex_match(raw,m,pattern)) return {};
    std::string amount=m[1].str()+m[3].str();
    std::erase(amount,',');
    auto v=decimal(amount);
    if (!v) return {};
    *v*=m[4].str()=="万"?10000.0:m[4].str()=="亿"?100000000.0:1.0;
    if (*v>=1e14) return {};
    return *v;
}
}

Json parse_fee(View bytes,View expected) {
    auto html=decode_page(bytes);
    if (!expected.empty()) {
        auto at=html.find("<title>"), end=html.find("</title>");
        if (!valid_code(expected) || at>16384 || end==View::npos || end<at+7 || end-at>2048)
            throw FeedError("fee_identity");
        auto title=compact(html.substr(at+7,end-at-7));
        auto i=title.find("基金费率");
        if (i==View::npos) throw FeedError("fee_identity");
        View label=View(title).substr(0,i);
        if (!label.ends_with("("+std::string(expected)+")") && !label.ends_with("（"+std::string(expected)+"）"))
            throw FeedError("fee_identity");
    }
    Json result=Json::object();
    for (auto [label,key]:{std::pair{"申购费率","purchase"},std::pair{"赎回费率","redemption"}}) {
        Json scale;
        if (auto v=unambiguous_rate(html,label,scale)) result[std::string(key)+"_fee_rate"]=*v;
        if (!scale.is_null()) result[std::string(key)+"_fee_terms"]=std::move(scale);
    }
    for (const auto& table:tables(html)) {
        for (const auto& row:table) {
            for (std::size_t i=0;i+1<row.size();++i) {
                auto label=compact(row[i]), raw=compact(row[i+1]);
                if (label=="申购状态" || label=="赎回状态") {
                    auto state=status(raw,label=="申购状态"?"申购":"赎回");
                    if (state!="unknown")
                        result[label=="申购状态"?"purchase_status":"redeem_status"]=state;
                } else if (label=="日累计申购限额") {
                    if (raw=="无限额" || raw=="无限制" || raw=="不限额" || raw=="不限")
                        result["purchase_limit"]=nullptr;
                    else if (auto amount=limit(raw)) result["purchase_limit"]=*amount;
                } else if (label=="卖出确认日" && raw.starts_with("T+") && raw.size()<=5 &&
                            raw.size()>2 && raw.find_first_not_of("0123456789",2)==View::npos) {
                    result["redeem_days"]=std::stoi(raw.substr(2));
                }
            }
        }
    }
    if (result.empty()) throw FeedError("fee_unavailable");
    return result;
}

Json basic_fields(const Basic& b,const std::string& day) {
    Json result{{"code",b.code},{"name",b.name},{"market",fund_market(b.code)},{"hash",b.raw_hash}};
    for (auto& [key,value]:b.fields) {
        if (value.empty() || value=="--" || value=="---" || value=="暂无" || value=="无") continue;
        if (key=="基金类型" && value.size()<=60) result["fund_type"]=value;
        if (key=="跟踪标的" && value.find("无跟踪")==View::npos && value.size()<=200)
            result["index_code"]=value;
        if (key=="净资产规模") {
            auto end=value.find_first_not_of("0123456789.,");
            if (end!=View::npos && end>0) {
                auto n=value.substr(0,end);
                std::erase(n,',');
                auto v=decimal(n);
                auto unit=value.substr(end);
                if (v && *v>0 && *v<1e14 && (unit.starts_with("亿") || unit.starts_with("万")))
                    result["aum"]=unit.starts_with("亿") ? *v : *v/10000;
            }
        }
        if (key=="成立日期/规模" || key=="成立日期") {
            static const std::regex date(R"(^([0-9]{4})年([0-9]{2})月([0-9]{2})日)");
            std::smatch m;
            if (std::regex_search(value,m,date)) {
                auto d=m[1].str()+"-"+m[2].str()+"-"+m[3].str();
                if (iso_day(d) && d<=day) result["inception_date"]=d;
            }
        }
    }
    return result;
}

Json parse_holdings(View bytes,const std::string& day,View expected) {
    auto text=decode_page(bytes);
    auto start=text.find("content");
    if (start==View::npos || (start=text.find(':',start+7))==View::npos ||
        (start=text.find('"',start+1))==View::npos) throw FeedError("holding_envelope");
    auto end=text.find("arryear",start+1);
    if (end==View::npos || (end=text.rfind('"',end))==View::npos || end<=start)
        throw FeedError("holding_envelope");
    auto content=trim(View(text).substr(start+1,end-start-1));
    if (content.empty()) return {{"status","undisclosed"}};
    static const std::regex report(R"(([0-9]{4})年(第)?([1-4])季度)");
    std::smatch m;
    if (!std::regex_search(content,m,report)) {
        if (content.find("暂无")!=View::npos) return {{"status","undisclosed"}};
        throw FeedError("no_quarter");
    }
    if (!expected.empty()) {
        constexpr View prefix="//fund.eastmoney.com/";
        auto lead=View(content).substr(0,m.position());
        auto id=lead.find(prefix);
        if (!valid_code(expected) || id>4096 || !lead.substr(id+prefix.size()).starts_with(std::string(expected)+".html"))
            throw FeedError("holding_identity");
    }
    const char* ends[]={"","03-31","06-30","09-30","12-31"};
    auto q=m[3].str(), year=m[1].str(), date=year+"-"+ends[q[0]-'0'];
    if (!iso_day(date) || date>day) throw FeedError("future_holdings");
    auto section=m.suffix().str();
    if (std::regex_search(section,m,report)) section.resize(m.position());
    Json result{{"quarter",year+"Q"+q},{"report_date",date},{"holdings",Json::array()}};
    auto content_tables=tables(section);
    if (content_tables.empty()) {
        if (section.find("本报告期末未持有股票")!=View::npos || section.find("本期末未持有股票")!=View::npos) {
            result["status"]="empty";
            return result;
        }
        if (section.find("暂无")!=View::npos || section.find("未披露")!=View::npos)
            return {{"status","undisclosed"}};
        throw FeedError("holdings_table");
    }
    int rank=0;
    double sum=0;
    std::set<std::string> seen;
    for (const auto& row:content_tables.front()) {
        if (row.empty() || row[0]=="序号" || row[0]=="排名") continue;
        if (row.size()<7 || ++rank>10 || row[0]!=std::to_string(rank) || row[2].empty()
            || row[2].size()>300 || !seen.insert(row[1]).second) throw FeedError("holding_row");
        auto code=row[1], token=row[6];
        bool numeric_code=(code.size()==5 || code.size()==6) &&
            code.find_first_not_of("0123456789")==View::npos;
        bool foreign=code.size()>=2 && code.size()<=5 &&
            code.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ")==View::npos;
        if (!numeric_code && !foreign) throw FeedError("holding_code");
        if (token.ends_with("%")) token.pop_back();
        auto pct=decimal(token);
        if (!pct || *pct<=0 || (sum+=*pct)>100.000001) throw FeedError("holding_weight");
        Json shares=nullptr;
        if (row.size()>7) {
            auto quantity=row[7]; std::erase(quantity,',');
            if (auto n=decimal(quantity); n && *n>=0) shares=*n;
        }
        result["holdings"].push_back({{"code",code},{"rank",rank},{"name",row[2]},{"pct",*pct},{"shares",shares}});
    }
    if (!rank) throw FeedError("holding_empty_table");
    result["status"]="ok";
    return result;
}
} // namespace jkc::ingest
