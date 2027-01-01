#pragma once
#include <cmath>
#include <charconv>
using Json=nlohmann::json;
using std::string;
inline bool pos(const Json& x){return x.is_number() && x.get<double>()>0;}
inline double rounded(double x,int places){
    char out[100];
    auto end=std::to_chars(out,out+sizeof(out),x,std::chars_format::fixed,places);
    check(end.ec==std::errc{} && std::isfinite(x));
    return std::stod(string(out,end.ptr));
}
inline Json premium(const Json& price,const Json& nav){
    auto micro=[](const Json& v){
        double x=v.get<double>();check(x>0 && x<1e8);
        auto n=std::llround(x*1000000);
        check(n>0 && n/1000000.0==x);
        return n;
    };
    auto p=micro(price),n=micro(nav);
    // Six decimal places in the ratio give four in percentage points.
    // Divide before multiplying to stay in signed 64-bit arithmetic.
    auto delta=std::abs(p-n);
    long long q=delta/n,rem=delta%n;
    check(q<100000000);
    for(int i=0;i<6;i++){
        rem*=10;q=q*10+rem/n;rem%=n;
    }
    if(2*rem>=n)++q;
    return (p<n?-double(q):double(q))/10000;
}
inline void merge(Json& r,const Json& quote,const string& day){
    if(quote.is_null() || (pos(r["close"]) && r["trade_date"]>=day))return;
    auto get=[&](const char* key){return quote.contains(key)?quote.at(key):Json(nullptr);};
    r["batch_id"]=quote.at("batch_id");
    r["suspension_status"]=quote.at("suspension_status");
    r["realtime_nav"]=nullptr;
    r["amount"]=get("realtime_amount");
    r["volume"]=get("volume");
    if(!pos(r["volume"]) || !pos(get("realtime_price"))){
        if(!pos(r["volume"]) && r["suspension_status"]!="suspended")r["suspension_status"]="unknown";
        Json reference=pos(r["volume"])?get("reference_price"):get("realtime_price");
        if(pos(reference)){
            r["reference_price"]=reference;
            r["reference_date"]=day;
            r["reference_time"]=quote.at("timestamp");
        }
        return;
    }
    r["realtime_price"]=get("realtime_price");
    r["price_time"]=quote.at("timestamp");
    r["reference_price"]=nullptr;
    r["price_source"]=get("fetch_source");
    r["price_basis"]="quote";
    r["realtime_amount"]=get("realtime_amount");
    for(auto key:{"change_pct","turnover_rate","limit_up","limit_down","volume_ratio","float_market_cap","total_market_cap","amplitude","prev_close"})r[key]=get(key);
    if(pos(get("float_share")))r["float_share"]=get("float_share");
    if(r["latest_nav_date"].is_string() && r["latest_nav_date"]<=day &&
       (r["nav_date"].is_null() || r["latest_nav_date"]>=r["nav_date"])){
        r["nav"]=r["latest_nav"];r["nav_date"]=r["latest_nav_date"];
    }
}
inline void normalize(Json& r,const string& day){
    for(auto k:{"close","realtime_price","nav","latest_nav"})if(!pos(r[k]))r[k]=nullptr;
    bool live=pos(r["realtime_price"]);
    Json price=live?r["realtime_price"]:r["close"];
    r["price"]=price;
    if(!live)r["price_time"]=nullptr;
    Json pd=live?Json(day):(pos(price)?r["trade_date"]:Json(nullptr));
    r["price_date"]=pd;
    if(pos(r["reference_price"])&&!r.contains("reference_date"))r["reference_date"]=r["trade_date"];
    if(pd!=day || r["price_basis"]=="adjusted" || r["price_basis"]=="fallback"){
        for(auto k:{"amount","volume"})if(!r.contains("reference_date")||r["reference_date"]!=day||r[k]!=0)r[k]=nullptr;
        r["turnover_rate"]=r["change_pct"]=nullptr;
    }
    if(!pos(r["nav"]) || !r["nav_date"].is_string() || (pd.is_string() && r["nav_date"]>pd))
        r["nav"]=r["nav_date"]=nullptr;
    if(!pos(r["latest_nav"])||!r["latest_nav_date"].is_string())r["latest_nav_date"]=r["latest_nav"]=nullptr;
    bool stale=pd!=day || r["nav_date"].is_null();
    r["nav_lagged"]=r["nav_date"].is_string() && pd.is_string() && r["nav_date"]<pd;
    r["is_stale"]=stale;
    Json pr=stale?Json(nullptr):premium(price,r["nav"]);
    r["premium_rate"]=pr;
    r["premium_status"]=pr.is_null()?Json(nullptr):Json(pr>0?"溢价":pr<0?"折价":"平价");
    if(live)r["realtime_premium"]=pr;
    if(!r.contains("batch_id") && pd!=day)r["suspension_status"]="unknown";
    auto state=r["suspension_status"];
    r["is_suspended"]=state=="trading"?Json(false):state=="suspended"?Json(true):Json(nullptr);
    r["status_unknown"]=r["is_suspended"].is_null();
    auto ps=r["purchase_status"],limit=r["purchase_limit"],rs=r["redeem_status"];
    Json can=(ps=="open"||ps=="restricted")?Json(true):ps=="suspended"?Json(false):Json(nullptr);
    if(limit==0)can=false;
    else if((ps=="restricted" && limit.is_null())||(limit.is_number()&&limit<0))can=nullptr;
    r["can_purchase"]=can;
    r["can_redeem"]=rs=="open"?Json(true):rs=="suspended"?Json(false):Json(nullptr);
    r["filter_amount"]=r["amount"];
    r["on_exchange_shares"]=r["float_share"];
    if(!pos(r["float_share"]) && pos(r["volume"]) && pos(r["turnover_rate"]))
        r["on_exchange_shares"]=rounded(r["volume"].get<double>()/r["turnover_rate"].get<double>(),2);
    Json prev=r.contains("prev_close")?r.at("prev_close"):Json(nullptr);
    if(!pos(prev) && pos(price) && r["change_pct"].is_number() && r["change_pct"]>-100)
        prev=price.get<double>()/(1+r["change_pct"].get<double>()/100);
    r["change_amount"]=pos(price)&&pos(prev)?Json(rounded(price.get<double>()-prev.get<double>(),4)):Json(nullptr);
    // Outside the quote day the legacy estimate bundle must expire.
    for(auto k:{"est_nav","est_change_pct","est_coverage","est_nav_time","est_generated_at","est_premium_rate"})r[k]=nullptr;
}
