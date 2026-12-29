#pragma once

#include "jkc/db.hpp"
#include "jkc/trade.hpp"
#include <algorithm>
#include <cctype>

namespace jkc::trade {
enum class Evidence { missing, reference, conflict, traded, rounded };
inline bool priced(Evidence v) { return v==Evidence::traded || v==Evidence::rounded; }

inline const Json& field(const Json& row,const char* key) {
    static const Json empty;
    const auto it=row.find(key);
    return it==row.end()?empty:*it;
}
inline std::string source(const Json& row,bool quote=false) {
    const auto& key=field(row,quote?"fetch_source":"price_source");
    const auto& value=quote || (key.is_string() && !key.get_ref<const std::string&>().empty())?
                      key:field(row,"data_source");
    if (!value.is_string()) return {};
    const auto& raw=value.get_ref<const std::string&>();
    const auto pos=raw.find_first_not_of(" \t\r\n");
    if (pos==std::string::npos) return {};
    auto result=raw.substr(pos,raw.find_last_not_of(" \t\r\n")-pos+1);
    for (auto& c:result) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return result;
}
inline bool number(const Json& v) { return v.is_number() && std::isfinite(v.get<double>()); }

// Do not let one quote invalidate a complete jsonb_to_recordset insert.
// Old JSON may express whole lots as e.g. 3.0. Keep those, never truncate
// fractional lots, and reject prices/amounts the daily record cannot hold.
inline bool fits_scale(const Json& value,double scale,double limit) {
    if (value.is_null()) return true;
    const auto x=value.get<double>();
    return x<limit && std::round(x*scale)/scale==x;
}

// Validate the original values before any null cleanup. Unmeasured turnover
// is valid for an independent trade. A stated zero is different.
inline Evidence inspect(const Json& row,bool quote=false) {
    if (row.is_null()) return Evidence::missing;
    const auto& price=field(row,quote?"realtime_price":"close");
    const auto& amount=field(row,quote?"realtime_amount":"amount");
    const auto& volume=field(row,"volume");
    const auto& open=field(row,"open");
    const auto& high=field(row,"high");
    const auto& low=field(row,"low");
    const auto src=source(row,quote);
    for (const auto* x:{&volume,&amount,&price,&open,&high,&low})
        if (!x->is_null() && (!number(*x) || *x<0)) return Evidence::conflict;
    if (!volume.is_null() && std::trunc(volume.get<double>())!=volume.get<double>())
        return Evidence::conflict;
    if (quote && (field(row,"rejected")==true ||
        (!volume.is_null() && volume>9'000'000'000'000'000LL) ||
        !fits_scale(price,10'000,1e8) || !fits_scale(amount,100,1e14) ||
        !fits_scale(open,10'000,1e8) || !fits_scale(high,10'000,1e8) ||
        !fits_scale(low,10'000,1e8))) return Evidence::conflict;
    if (src=="verified_zero") {
        if (quote || !price.is_null() || !open.is_null() || !high.is_null() || !low.is_null() ||
            volume!=0 || amount!=0) return Evidence::conflict;
        return Evidence::missing;
    }
    if (volume==0 && !amount.is_null() && amount!=0) return Evidence::conflict;
    if (price.is_null() || price==0) {
        if ((!volume.is_null() && volume!=0) || (!amount.is_null() && amount!=0))
            return Evidence::conflict;
        return price==0 && !quote?Evidence::conflict:Evidence::missing;
    }
    const bool halted=field(row,"suspension_status")=="suspended" ||
                      (quote && field(row,"is_suspended")==true);
    if (volume==0 || halted) return Evidence::reference;
    if (open==0 || high==0 || low==0 ||
        (!high.is_null() && (high<price || (!open.is_null() && high<open))) ||
        (!low.is_null() && (low>price || (!open.is_null() && low>open))))
        return Evidence::conflict;
    if (volume.is_null() && amount==0) return Evidence::conflict;
    if (volume.is_null() && (quote || src=="qt_close")) return Evidence::reference;
    const auto& origin=field(row,"amount_source");
    if (quote && !origin.is_null()) {
        if (origin=="qt_35_cny" || origin=="qt_37_wan") {
            if (amount.is_null() || amount==0) return Evidence::conflict;
        } else if ((origin!="qt_37_rounded_zero" && origin!="missing") || !amount.is_null())
            return Evidence::conflict;
    }
    if (amount==0 || (quote && origin=="qt_37_rounded_zero")) {
        if ((quote?src!="tencent":src!="tencent_kline" && src!="qt_close") || volume.is_null())
            return Evidence::conflict;
        auto upper=price.get<double>();
        for (const auto* v:{&open,&high}) if (!v->is_null()) upper=std::max(upper,v->get<double>());
        return rounded_wan_zero(upper,volume.get<double>())?Evidence::rounded:Evidence::conflict;
    }
    return Evidence::traded;
}
} // namespace jkc::trade
