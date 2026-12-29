#include "jkc/ingest/qt.hpp"
#include "jkc/ingest/estimate.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <set>

namespace jkc::ingest {
using std::string;
using View=std::string_view;
namespace {
double rounded(double n,int digits) {
    // Decimal-place nearest-even roundtrip of the floating result. Multiplying
    // by 10^digits before rounding would change the legacy binary tie cases.
    char out[80];
    auto r=std::to_chars(out,out+sizeof(out),n,std::chars_format::fixed,digits);
    if (r.ec!=std::errc{}) throw FeedError("round_range");
    auto value=decimal(View(out,r.ptr-out));
    if (!value) throw FeedError("round_range");
    return *value;
}
bool is_index(View symbol) {
    return symbol.starts_with("sh000") || symbol.starts_with("sh931") ||
           symbol.starts_with("sh932") || symbol.starts_with("sz399") || symbol.starts_with("sh93");
}
}

string asset_symbol(View code) {
    if (code.find_first_not_of("0123456789")!=View::npos) return {};
    if (code.size()==5) return "hk"+string(code);
    if (code.size()!=6) return {};
    if (code.starts_with("920") || code.front()=='8' || code.front()=='4') return "bj"+string(code);
    if (code.front()=='6' || code.front()=='5') return "sh"+string(code);
    if (code.front()=='0' || code.front()=='3' || code.front()=='1') return "sz"+string(code);
    return {};
}
bool current_asset(View symbol,Second stamp,Second now) {
    if (stamp>now+30 || day_of(stamp)!=day_of(now)) return false;
    auto hk=symbol.starts_with("hk");
    int noon=hk?at(12):at(11,30), end=hk?at(16):at(15);
    int s=second_of(stamp),n=second_of(now);
    int anchor=n>=end?end:(n>=noon && n<at(13))?noon:n;
    if (s<at(9,25) || (s>noon && s<at(13)) || s>end+600) return false;
    if ((n>=at(13) && s<at(13)) || (n>=end && s<end)) return false;
    return s>=anchor-360;
}

AssetSet parse_assets(const string& raw,const std::set<string>& requested,Second now) {
    auto bytes=decode_page(raw);
    AssetSet result;
    std::set<string> seen;
    std::optional<string> original;
    for (auto expr:split(bytes,';')) {
        auto row=trim(expr);
        if (row.empty() || row=="v_pv_none_match=\"1\"") continue;
        auto p=row.find("=\"");
        if (!row.starts_with("v_") || p==string::npos || p<4 || row.size()<p+3 || row.back()!='"')
            throw FeedError("asset_format");
        auto sym=row.substr(2,p-2);
        if (!requested.contains(sym) || !seen.insert(sym).second) throw FeedError("asset_identity");
        auto f=split(View(row).substr(p+2,row.size()-p-3),'~');
        if (f.size()<33) continue;
        if (f[2]!=View(sym).substr(2)) throw FeedError("asset_identity");
        QtTrade trade;
        try { trade=qt_trade(f); } catch (const FeedError&) { continue; }
        auto price=trade.price,prior=decimal(f[4]),change=decimal(f[32]);
        if (!price || !prior || !change || !in_ohlc_range(*price,trade.open,trade.high,trade.low) || *prior<=0 ||
            *change<=-100 || *change>=1000000 || (!is_index(sym) &&
              (!trade.lots || *trade.lots<=0 || *trade.lots>=100000000000000LL))) continue;
        Second stamp;
        try { stamp=quote_time(f[30]); } catch(const std::exception&) {continue;}
        if (!current_asset(sym,stamp,now)) continue;
        // Guard against a change field from another instrument or an unfinished quote.
        if (std::abs((*price / *prior - 1)*100 - *change)>0.03+0.1/ *prior) continue;
        AssetQuote quote{*price,*change,stamp,sha256(expr)};
        if (!is_index(sym) && sym.size()==8 && asset_symbol(View(sym).substr(2))==sym &&
            second_of(stamp)>=at(15) && second_of(stamp)<=at(15,10) && stamp<=now) {
            try {
                // Preserve both wire units for audit. Never promote a
                // coarsely rounded zero to a measured turnover amount.
                Json turnover=trade.wan?Json(*trade.wan):Json(nullptr);
                Json yuan=trade.yuan?Json(*trade.yuan):Json(nullptr);
                if (!original) original=sha256(raw);
                quote.closing={{"code",sym.substr(2)},{"market",sym.substr(0,2)},
                    {"close",fixed_decimal(f[3],12,4)},{"change_pct",*change},
                    {"volume",fixed_decimal(f[6],14,0)},{"ten_thousands",turnover},
                    {"amount_source",trade.amount_source},{"amount_35_cny",yuan},
                    {"at",iso_time(stamp)},{"captured",iso_time(now)},{"sha",*original}};
            } catch (const FeedError&) {
                // An unrepresentable daily field cannot promote a partial bar.
                quote.closing=nullptr;
            }
        }
        result.emplace(sym,std::move(quote));
    }
    return result;
}

std::optional<Json> calculate_estimate(const Basis& b,const AssetSet& quotes) {
    if (!std::isfinite(b.nav) || b.nav<=0 || b.positions.empty() || b.positions.size()>10) return {};
    std::set<std::string> seen;
    double weight=0,coverage=0,holdings=0,index=0;
    Json details=Json::array(), index_detail=nullptr;
    auto lookup=[&](const string& symbol) -> const AssetQuote* {
        auto i=quotes.find(symbol);
        if (symbol.empty() || i==quotes.end() || !std::isfinite(i->second.change_pct)
            || i->second.change_pct<=-100 || i->second.change_pct>=1000000) return nullptr;
        return &i->second;
    };
    Second earliest=0,latest=0;
    auto retain=[&](const AssetQuote& q) {
        if (!earliest || q.at<earliest) earliest=q.at;
        latest=std::max(latest,q.at);
    };
    for (auto& p:b.positions) {
        if (p.code.empty() || !seen.insert(p.code).second || !std::isfinite(p.weight)
            || p.weight<=0 || (weight+=p.weight)>100.000001) return {};
        Json detail{{"code",p.code},{"name",p.name},{"weight",rounded(p.weight,2)},
                    {"change_pct",nullptr},{"contrib",nullptr},{"source_at",nullptr}};
        if (auto q=lookup(p.symbol)) {
            retain(*q);
            auto contribution=p.weight*q->change_pct/100;
            coverage+=p.weight;
            holdings+=contribution;
            detail["change_pct"]=rounded(q->change_pct,2);
            detail["contrib"]=rounded(contribution,4);
            detail["source_at"]=iso_time(q->at);
        }
        details.push_back(std::move(detail));
    }
    double quoted=coverage;
    if (weight<100) {
        if (auto q=lookup(b.index)) {
            retain(*q);
            auto remaining=100-weight;
            coverage+=remaining;
            index=remaining*q->change_pct/100;
            index_detail={{"code",b.index},{"weight",rounded(remaining,2)},
                         {"change_pct",rounded(q->change_pct,2)},{"contrib",rounded(index,4)},
                         {"proxy",b.proxy},{"source_at",iso_time(q->at)}};
        }
    }
    if (coverage<30) return {};
    auto change=holdings+index;
    auto est=rounded(b.nav*(1+change/100),4);
    if (!std::isfinite(est) || est<=0 || est>=100000000) return {};
    return Json{{"est_nav",est},{"est_change_pct",rounded(change,2)},
            {"holdings_contrib",rounded(holdings,2)},{"index_contrib",rounded(index,2)},
            {"coverage",rounded(coverage,2)},{"nav",b.nav},{"nav_date",b.nav_date},
            {"report_date",b.report},{"holding_coverage",rounded(weight,2)},
            {"quoted_holdings",rounded(quoted,2)},{"holding_details",std::move(details)},
            {"index_detail",std::move(index_detail)},{"quality","estimated"},
            {"earliest_source_at",iso_time(earliest)},{"latest_source_at",iso_time(latest)}};
}
int checkpoint(int slot) {
    return slot<=at(15,10)?slot:86400+slot/3600;
}
} // namespace jkc::ingest
