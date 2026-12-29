#include "jkc/ingest/qt.hpp"
#include "jkc/trade.hpp"
#include <algorithm>
#include <cmath>

namespace jkc::ingest {
namespace {
using View=std::string_view;
bool missing(View value) {
    return value.empty() || value=="-" || value=="--";
}
std::optional<double> price(View raw) {
    if (missing(raw)) return {};
    auto value=decimal(fixed_decimal(raw,12,4));
    if (!value) throw FeedError("quote_price");
    return value;
}
std::int64_t as_scaled(View raw,int scale) {
    // Values are already checked and normalized by fixed_decimal.
    std::int64_t result=0;
    bool fraction=false;
    for (char c:raw) {
        if (c=='.') {fraction=true;continue;}
        if (fraction) --scale;
        result=result*10+(c-'0');
    }
    for (int i=0;i<scale;++i) result*=10;
    return result;
}
}
bool in_ohlc_range(double close,std::optional<double> open,std::optional<double> high,
                   std::optional<double> low) {
    auto ok=[](double n){return std::isfinite(n) && n>0 && n<1e8;};
    return ok(close) && (!open || ok(*open)) &&
        (!high || (ok(*high) && *high>=close && (!open || *high>=*open))) &&
        (!low || (ok(*low) && *low<=close && (!open || *low<=*open)));
}
bool small_qt_trade(double close,std::optional<double> open,std::optional<double> high,
                    std::int64_t lots) {
    return in_ohlc_range(close,open,high,{}) &&
        trade::rounded_wan_zero(std::max({close,open.value_or(0),high.value_or(0)}),lots);
}
Json QtTrade::amount() const {
    if (!fen) return nullptr;
    return static_cast<double>(*fen)/100;
}
QtTrade qt_trade(const std::vector<View>& f) {
    auto field=[&](std::size_t i){return i<f.size()?f[i]:View{};};
    QtTrade q;
    q.price=price(field(3));
    q.open=price(field(5));
    q.high=price(field(33));
    q.low=price(field(34));
    if (!missing(field(6))) {
        auto lots=as_scaled(fixed_decimal(field(6),16,0),0);
        if (lots>9000000000000000LL) throw FeedError("quote_volume");
        q.lots=lots;
    }
    bool no_trade=q.lots && *q.lots==0;
    if (!no_trade && q.price && *q.price>0 && !in_ohlc_range(*q.price,q.open,q.high,q.low))
        throw FeedError("quote_range");
    if (q.lots && *q.lots>0 && (!q.price || *q.price<=0)) throw FeedError("quote_price");

    std::optional<std::int64_t> coarse;
    if (!missing(field(37))) {
        q.wan=fixed_decimal(field(37),16,6);
        coarse=as_scaled(*q.wan,6);
    }
    if (!missing(field(35))) {
        auto triple=split(field(35),'/');
        if (triple.size()!=3) throw FeedError("quote_triple");
        auto latest=price(triple[0]);
        auto lots=as_scaled(fixed_decimal(triple[1],16,0),0);
        if (!q.lots || *q.lots!=lots || !(latest==q.price || (no_trade && latest==0)))
            throw FeedError("quote_triple");
        if (!missing(triple[2])) {
            q.yuan=fixed_decimal(triple[2],16,2);
            q.fen=as_scaled(*q.yuan,2);
            q.amount_source="qt_35_cny";
            if ((*q.fen==0)!=no_trade || (coarse &&
                (std::abs(*q.fen-*coarse)>=1000000 || (no_trade && *coarse>0))))
                throw FeedError("quote_turnover");
        }
    }
    if (!q.fen && coarse) {
        if (*coarse==0 && !no_trade) {
            if (!q.lots || !q.price || !small_qt_trade(*q.price,q.open,q.high,*q.lots))
                throw FeedError("quote_turnover");
            q.amount_source="qt_37_rounded_zero";
        } else {
            if (no_trade && *coarse>0) throw FeedError("quote_turnover");
            q.fen=coarse;
            q.amount_source="qt_37_wan";
        }
    }
    if (q.fen && as_scaled(fixed_decimal(q.amount().dump(),16,2),2)!=*q.fen)
        throw FeedError("quote_turnover");
    return q;
}
} // namespace jkc::ingest
