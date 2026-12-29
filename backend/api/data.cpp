#include "market.hpp"
#include "jkc/price_evidence.hpp"
#include "../storage/proof.hpp"
#include <algorithm>
#include <set>

namespace jkc::api {
namespace {
Json collect(const Result& rows) {
    auto result=Json::array();
    for (std::size_t i=0;i<rows.size();++i) result.push_back(rows.json(i,"row"));
    return result;
}

void assets(Server& server,Pool& pool) {
    server.Get("/api/v1/assets",[&pool](const Request& req,Response& res) {
        const int page=integer(req,"page",1,1,1000000),size=integer(req,"size",50,1,100);
        auto db=pool.acquire();
        auto result=db.exec(R"SQL(
            WITH matching AS MATERIALIZED (
                SELECT code,name,asset_type,market,updated_at FROM asset_master
                WHERE ($1='' OR strpos(code,$1)>0 OR strpos(name,$1)>0) AND ($2='' OR asset_type=$2)
            ), selected AS (
                SELECT * FROM matching ORDER BY code LIMIT $3 OFFSET $4
            )
            SELECT (SELECT count(*) FROM matching) AS count,
                   coalesce(jsonb_agg(to_jsonb(selected) ORDER BY code),'[]') AS items
            FROM selected
        )SQL",{query(req,"search",{},128),query(req,"asset_type",{},60),
            std::to_string(size),std::to_string((page-1)*size)});
        const auto count=std::stoll(result.get(0,"count"));
        ok(res,result.json(0,"items"),{{"total",count},{"page",page},{"size",size},{"total_pages",(count+size-1)/size}});
    });
    server.Get(R"(/api/v1/assets/([a-zA-Z0-9_.-]{1,12})(?:/(funds|chart))?)",
        [&pool](const Request& req,Response& res) {
            const auto code=req.matches[1].str(),action=req.matches[2].str();
            auto db=pool.acquire();
            Transaction tx(db);
            db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
            auto detail=db.exec("SELECT to_jsonb(a) AS row FROM (SELECT code,name,asset_type,market,"
                                "updated_at FROM asset_master WHERE code=$1) a",{code});
            if (detail.empty()) throw Error(404,"资产不存在");
            Json data;
            if (action=="chart") {
                const auto days=std::to_string(integer(req,"days",30,1,365));
                auto rows=db.exec(R"SQL(
                    SELECT to_jsonb(p) AS row FROM (
                        SELECT trade_date,trade_date AS date,
                               CASE WHEN close>0 AND close<'Infinity'::numeric THEN close END AS close,
                               change_pct,volume,amount FROM asset_daily WHERE code=$1 AND trade_date<=current_date
                        ORDER BY trade_date DESC LIMIT $2
                    ) p ORDER BY trade_date
                )SQL",{code,days});
                data=collect(rows);
            } else if (action=="funds") {
                // Avoid returning stale constituents when a later report has
                // already superseded the report containing this asset.
                auto rows=db.exec(R"SQL(
                    SELECT to_jsonb(p) AS row FROM (
                        SELECT m.fund_code,m.weight,m.report_date,f.name,f.fund_type
                        FROM fund_asset_map m JOIN fund_info f ON f.code=m.fund_code
                        WHERE m.asset_code=$1 AND m.report_date<=current_date
                            AND NOT EXISTS(SELECT 1 FROM fund_asset_map newer
                              WHERE newer.fund_code=m.fund_code AND newer.report_date>m.report_date
                                AND newer.report_date<=current_date)
                            AND NOT EXISTS(SELECT 1 FROM fund_holdings h
                              WHERE h.code=m.fund_code AND h.report_date>m.report_date
                                AND h.report_date<=current_date)
                        ORDER BY m.weight DESC NULLS LAST,m.fund_code LIMIT 10000
                    ) p
                )SQL",{code});
                data=collect(rows);
            } else data=detail.json(0,"row");
            tx.commit();
            ok(res,data);
        });
}

using Fields=std::set<std::string>;
const Fields fund_fields={"trade_date","open","high","low","close","volume","amount","nav","nav_date",
                          "premium_rate","turnover_rate","change_pct","float_share","total_share",
                          "nav_type","data_source","fetch_batch_id"};
const Fields asset_fields={"trade_date","open","high","low","close","volume","amount","change_pct"};
void fields_of(const std::string& raw,const Fields& allowed,Fields& result,Json& ignored) {
    if (raw.empty()) { result=allowed; return; }
    for (std::size_t i=0;i<raw.size();) {
        auto pos=raw.find(',',i);
        auto k=raw.substr(i,pos-i);
        const auto first=k.find_first_not_of(" \t");
        if (first!=std::string::npos) {
            k=k.substr(first,k.find_last_not_of(" \t")-first+1);
            if (allowed.contains(k)) result.insert(k);
            else if (k.size()<=48 && k.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_")==std::string::npos)
                ignored.push_back(k);
            else throw Error(422,"字段无效");
        }
        if (pos==std::string::npos) break;
        i=pos+1;
    }
    result.insert("trade_date");
}

void data_query(Pool& pool,const Request& req,Response& res,const std::string& type,const std::string& code) {
    const bool batch=type=="batch",fund=type!="asset";
    auto codes=batch?parse_codes(query(req,"codes",{},512),20):std::vector<std::string>{code};
    const auto limit=batch?20001:integer(req,"limit",60,1,1000);
    auto from=query(req,"from_date"),to=query(req,"to_date");
    try {
        if (!from.empty()) archive::parse_day(from);
        if (!to.empty()) archive::parse_day(to);
    } catch (const std::invalid_argument&) { throw Error(422,"日期格式无效"); }
    Fields fields;
    Json ignored=Json::array();
    fields_of(query(req,"fields",{},1024),fund?fund_fields:asset_fields,fields,ignored);
    if (batch) fields.insert("code");
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
    auto range=db.exec(R"SQL(
        WITH dates AS (SELECT least(coalesce(nullif($1,'')::date,current_date),current_date) AS end_date)
        SELECT least(coalesce(nullif($2,'')::date,end_date-60),end_date) AS start_day,
               least(current_date,greatest(nullif($2,'')::date,end_date)) AS end_day FROM dates
    )SQL",{to,from});
    from=range.get(0,"start_day");
    to=range.get(0,"end_day");
    const std::string fund_sql=R"SQL(
        SELECT to_jsonb(p) AS row FROM (
            SELECT code,trade_date,open,high,low,close,volume,amount,nav,nav_date,turnover_rate,
                   change_pct,float_share,total_share,nav_type,data_source,fetch_batch_id,suspension_status,
                   lower(btrim(coalesce(data_source,''))) ~ '(^fallback$|qfq|hfq|前复权|后复权|^复权$|(^|[^a-z])adjusted([^a-z]|$))' AS adjusted
            FROM fund_daily WHERE code IN (SELECT jsonb_array_elements_text($1::jsonb))
              AND trade_date BETWEEN $2 AND $3 ORDER BY code,trade_date LIMIT $4
        ) p
    )SQL";
    const std::string asset_sql=R"SQL(
        SELECT to_jsonb(p) AS row FROM (
            SELECT code,trade_date,close,change_pct,volume,amount,
                to_jsonb(d)->'open' AS open,to_jsonb(d)->'high' AS high,to_jsonb(d)->'low' AS low
            FROM asset_daily d WHERE code IN (SELECT jsonb_array_elements_text($1::jsonb))
              AND trade_date BETWEEN $2 AND $3 ORDER BY code,trade_date LIMIT $4
        ) p
    )SQL";
    auto rows=db.exec(fund?fund_sql:asset_sql,{Json(codes).dump(),from,to,std::to_string(limit)});
    tx.commit();
    if (batch && rows.size()>20000) throw Error(422,"查询范围过大，请按日期或代码拆分");
    Json data=Json::array();
    for (std::size_t i=0;i<rows.size();++i) {
        auto row=rows.json(i,"row");
        if (fund) {
            const auto evidence=trade::inspect(row);
            if (!stored_price(row)) row["close"]=nullptr;
            if (evidence==trade::Evidence::rounded) row["amount"]=nullptr;
            if (evidence==trade::Evidence::conflict || row.at("adjusted")==true) {
                for (auto k:{"open","high","low","volume","amount","turnover_rate","change_pct"}) row[k]=nullptr;
            }
            if (!positive(row.at("nav")) || row.at("nav_type")!="confirmed" ||
                !row.at("nav_date").is_string() || row.at("nav_date")>row.at("trade_date")) {
                row["nav"]=nullptr;
                row["nav_date"]=nullptr;
            }
            row["premium_rate"]=premium(row.at("close"),row.at("nav"));
        } else if (!positive(row.at("close"))) row["close"]=nullptr;
        for (auto key:{"volume","amount","float_share","total_share","turnover_rate"})
            if (row.contains(key) && (!finite_number(row.at(key)) || row.at(key)<0)) row[key]=nullptr;
        Json projected=Json::object();
        for (const auto& k:fields) {
            const auto& value=row.at(k);
            if (k=="trade_date" || k=="nav_date" || k=="data_source" || k=="nav_type" ||
                k=="fetch_batch_id" || k=="code" || finite_number(value)) projected[k]=value;
            else projected[k]=nullptr;
        }
        data.push_back(std::move(projected));
    }
    Json meta={{"from_date",from},{"to_date",to},{"count",data.size()},{"total",data.size()},{"ignored_fields",ignored}};
    if (batch) meta["codes"]=codes;
    else meta["code"]=code;
    ok(res,data,meta);
}
} // namespace

void register_data(Server& server,Pool& pool) {
    assets(server,pool);
    server.Get(R"(/api/v1/data/fund/([0-9]{6}))",[&pool](const Request& req,Response& res) {
        data_query(pool,req,res,"fund",req.matches[1].str());
    });
    server.Get(R"(/api/v1/data/asset/([a-zA-Z0-9_.-]{1,12}))",[&pool](const Request& req,Response& res) {
        data_query(pool,req,res,"asset",req.matches[1].str());
    });
    server.Get("/api/v1/data/batch",[&pool](const Request& req,Response& res) {
        data_query(pool,req,res,"batch","");
    });
}
} // namespace jkc::api
