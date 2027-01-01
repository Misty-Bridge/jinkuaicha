#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace jkc::history {
// Historical presentation only. Do not link this to model snapshots, original
// receipts, pricing, NAV selection, or the intraday board.
inline constexpr char available[]=R"SQL(
 SELECT 1 FROM pg_catalog.pg_class v
 WHERE v.oid=pg_catalog.to_regclass('public.jkc_history_supplement')
 AND v.relkind='v' AND NOT EXISTS (
  SELECT FROM unnest(ARRAY['code','trade_date','kind','amount','recorded_at','observed_at']) AS names(col)
  WHERE NOT pg_catalog.has_column_privilege(v.oid,col,'SELECT'))
)SQL";
inline constexpr char lookup[]=R"SQL(
 SELECT jsonb_build_object('date',trade_date,'kind',kind,'amount',amount,
  'source','archive_supplement','asof_eligible',false,
  'observed_at',observed_at,'recorded_at',recorded_at) AS item
 FROM public.jkc_history_supplement
 WHERE code=$1 AND trade_date >= $2::date
)SQL";
inline void overlay(nlohmann::json& points,const nlohmann::json& item) {
    for (auto& p:points) {
        if (p.at("date")!=item.at("date") || !p.at("amount").is_null()) continue;
        const auto& amount=item.at("amount");
        if (item.at("kind")=="no_trade" && amount==0 && p.at("price").is_null() &&
            p.at("volume").is_null() && p.at("price_source").is_null()) {
            p["volume"]=0;
            p["amount"]=0;
            if (p.contains("suspension_status")) p["suspension_status"]="unknown";
        } else if (item.at("kind")=="amount" && amount.is_number() && amount>0 &&
                   p.at("price").is_number() && p.at("price")>0 &&
                   p.at("volume").is_number() && p.at("volume")>0) {
            p["amount"]=amount;
        } else continue;
        p["supplement"]=item;
        return;
    }
}
} // namespace jkc::history
