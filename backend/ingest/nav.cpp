#include "jkc/ingest/trade.hpp"
#include "jkc/ingest/nav.hpp"
#include <algorithm>
#include <map>
#include <set>
#include "jkc/ingest/readers.hpp"

namespace jkc::ingest {
namespace {
using std::string;
const string& str(const Json& v) { return v.get_ref<const string&>(); }
void ensure(bool condition,const char* why) { if (!condition) throw FeedError(why); }
void matches(const Json& record,const string& code) {
    ensure(record.is_object(),"structure");
    for (auto key:{"FCODE","FUND_CODE","fundCode","FundCode","FUNDCODE"})
        if (record.contains(key)) ensure(record.at(key)==code,"code_mismatch");
}
std::string source_status(const Json& row,const char* column,const char* direction) {
    if (!row.contains(column) || !row.at(column).is_string()) return "unknown";
    return status(str(row.at(column)),direction);
}
} // namespace

static Json nav_page(std::string_view bytes,const string& code,const string& day,Json* earlier) {
    ensure(valid_code(code) && iso_day(day),"invalid_request");
    auto doc=strict_json(bytes);
    matches(doc,code);
    ensure(doc.contains("ErrCode") && doc.at("ErrCode").is_number_integer() &&
           doc.at("ErrCode")==0,"business");
    ensure(doc.contains("Data"),"structure");
    auto& data=doc.at("Data");
    matches(data,code);
    ensure(data.contains("LSJZList") && data.at("LSJZList").is_array(),"structure");
    auto& rows=data.at("LSJZList");
    if (doc.contains("TotalCount")) {
        auto& count=doc.at("TotalCount");
        ensure(count.is_number_integer() && count>=rows.size() && (!rows.empty() || count==0),"structure");
    }
    ensure(!rows.empty(),"empty");
    ensure(rows.size()<=5,"structure");
    std::map<string,Json> by_date;
    for (auto& row:rows) {
        matches(row,code);
        ensure(row.contains("FSRQ") && row.contains("DWJZ"),"structure");
        if (!row.at("FSRQ").is_string() || !iso_day(str(row.at("FSRQ")))) continue;
        auto date=str(row.at("FSRQ"));
        ensure(date<=day,"future");
        auto& val=row.at("DWJZ");
        ensure(val.is_string() || val.is_number() || val.is_null(),"structure");
        auto n=numeric(val);
        if (!n || *n<=0) continue;
        auto value=fixed_decimal(val.is_string()?trim(str(val)):val.dump(),12,4);
        Json delta=nullptr;
        for (auto column:{"JZZZL","RZZL"}) {
            if (!row.contains(column)) continue;
            if (auto v=numeric(row.at(column)); v && std::abs(*v)<1e6) {
                ensure(delta.is_null() || delta==*v,"conflict");
                delta=*v;
            }
        }
        Json item={{"code",code},{"nav",value},{"nav_date",date},{"nav_change_pct",delta},
           {"purchase_status",source_status(row,"SGZT","申购")},
           {"redeem_status",source_status(row,"SHZT","赎回")}};
        auto [it,added]=by_date.emplace(date,item);
        ensure(added || it->second==item,"conflict");
    }
    ensure(!by_date.empty(),"no_value");
    auto result=std::move(by_date.rbegin()->second);
    result["sha256"]=sha256(bytes);
    if (earlier) {
        for (auto it=by_date.begin();it!=std::prev(by_date.end());++it)
            earlier->push_back({{"code",code},{"day",it->first},{"nav",it->second.at("nav")}});
    }
    return result;
}

Json parse_nav(std::string_view bytes,const string& code,const string& day) {
    return nav_page(bytes,code,day,nullptr);
}

// A single LSJZ page may reveal two sessions at once. Keep older disclosures
// as dated observations only. They must never alter sealed rows, fee status,
// the latest NAV order or the recorded time of a prior decision.
static auto capture_late(Connection& db,const Job& j,const Json& earlier) {
    return db.exec(R"(
        WITH data AS (
          SELECT v.code,v.day,n.observed_at,n.sha256,jsonb_build_object('nav',v.nav) AS value
          FROM jsonb_to_recordset($1::jsonb) v(code text,day date,nav numeric)
          JOIN jkc_ingest_nav_order n ON n.code=v.code AND n.batch_id=$2
             AND n.schedule_epoch=$3::bigint AND v.day<n.nav_date
          JOIN trade_calendar t ON t.trade_date=v.day AND t.is_trading
          JOIN fund_daily d ON d.code=v.code AND d.trade_date=v.day
          WHERE v.nav>0 AND (d.nav_date<d.trade_date OR (d.nav_date IS NULL AND d.nav IS NULL))
        )
        INSERT INTO jkc_ingest_fact(day,kind,code,source,observed_at,quality,unit,batch_id,digest,value,prior_id)
        SELECT d.day,'nav_late',d.code,'lsjz',d.observed_at,'confirmed','CNY/share',$2,d.sha256,d.value,old.id
        FROM data d LEFT JOIN LATERAL (
            SELECT id,value FROM jkc_ingest_fact f WHERE f.kind='nav_late' AND f.day=d.day AND f.code=d.code
            ORDER BY id DESC LIMIT 1
        ) old ON true WHERE old.value IS DISTINCT FROM d.value
    )",{earlier.dump(),j.batch_id(),std::to_string(midnight(j.day)+j.slot)}).affected();
}

Json save_nav(Connection& db,const Job& j,const Json& items) {
    if (!items.is_array() || items.empty() || items.size()>300) throw FeedError("nav_batch");
    std::set<string> codes;
    auto rank=midnight(j.day)+j.slot;
    for (const auto& v:items) {
        auto& c=str(v.at("code"));auto& d=str(v.at("nav_date"));
        auto raw=fixed_decimal(str(v.at("nav")),12,4);
        auto stamp=parse_time(str(v.at("observed_at")));
        ensure(valid_code(c) && codes.insert(c).second && iso_day(d) && d<=j.day &&
               raw!="0" && stamp>=j.due && stamp<j.deadline && day_of(stamp)==j.day,
               "nav_manifest");
    }
    if (db.exec("SELECT pg_try_advisory_xact_lock(1882,1228) AS held").get(0,"held")!="t")
        throw FeedError("nav_busy");
    // Rank by durable scheduled slot, not receipt time. A later-day official
    // publication never authorizes overwriting its history with an old replay.
    auto accepted=db.exec(R"(
        INSERT INTO jkc_ingest_nav_order
            (code,nav_date,nav,observed_at,batch_id,schedule_epoch,purchase_status,redeem_status,nav_change_pct,sha256)
        SELECT code,nav_date,nav,observed_at,$2,$3::bigint,purchase_status,redeem_status,nav_change_pct,sha256
          FROM jsonb_to_recordset($1::jsonb) v(code text,nav_date date,nav numeric,observed_at timestamptz,
              purchase_status text,redeem_status text,nav_change_pct numeric,sha256 text)
          ORDER BY code
        ON CONFLICT(code,nav_date) DO UPDATE SET nav=excluded.nav,observed_at=excluded.observed_at,
          batch_id=excluded.batch_id,schedule_epoch=excluded.schedule_epoch,
          purchase_status=excluded.purchase_status,redeem_status=excluded.redeem_status,
          nav_change_pct=excluded.nav_change_pct,sha256=excluded.sha256
        WHERE jkc_ingest_nav_order.schedule_epoch<excluded.schedule_epoch
        RETURNING code
    )",{items.dump(),j.batch_id(),std::to_string(rank)});
    if (accepted.empty()) return {{"accepted",0},{"written",0},{"synced",0}};
    std::set<string> names;
    for (std::size_t i=0;i<accepted.size();++i) names.insert(accepted.get(i,"code"));
    Params p={j.batch_id(),Json(names).dump()};
    // Date is authoritative. An LSJZ-only row is explicitly unknown even if
    // an older installation's DEFAULT says trading. Conflict updates never touch trading state.
    auto changed=db.exec(R"(
        INSERT INTO fund_daily AS d(code,trade_date,nav,nav_date,nav_type,nav_source,premium_rate,suspension_status)
        SELECT n.code,n.nav_date,n.nav,n.nav_date,'confirmed','lsjz',NULL,'unknown'
          FROM jsonb_array_elements_text($2::jsonb) c
          JOIN jkc_ingest_nav_order n ON n.code=c.value AND n.batch_id=$1
        ORDER BY n.code
        ON CONFLICT(code,trade_date) DO UPDATE SET
          nav=excluded.nav,nav_date=excluded.nav_date,nav_type='confirmed',nav_source='lsjz',
          premium_rate=CASE WHEN )"+dated_trade_sql+R"(
            THEN round((d.close-excluded.nav)/excluded.nav*100,4) END, updated_at=clock_timestamp()
        WHERE (d.nav,d.nav_date,d.nav_type,d.nav_source,d.premium_rate)
          IS DISTINCT FROM (excluded.nav,excluded.nav_date,'confirmed'::varchar,'lsjz'::varchar,
            CASE WHEN )"+dated_trade_sql+R"(
            THEN round((d.close-excluded.nav)/excluded.nav*100,4) END)
    )",p);
    auto check=db.exec(R"(
        SELECT count(*) n FROM jsonb_array_elements_text($2::jsonb) c
        JOIN jkc_ingest_nav_order s ON s.code=c.value AND s.batch_id=$1
        JOIN fund_daily d ON d.code=s.code AND d.trade_date=s.nav_date
         WHERE d.nav_date=d.trade_date AND d.nav=s.nav AND d.nav_type='confirmed' AND d.nav_source='lsjz'
          AND d.premium_rate IS NOT DISTINCT FROM CASE
            WHEN )"+dated_trade_sql+R"(
            THEN round((d.close-s.nav)/s.nav*100,4) END
    )",p);
    if (std::stoul(check.get(0,"n"))!=names.size()) throw FeedError("nav_readback");
    auto synced=db.exec(R"(
        WITH eligible AS MATERIALIZED (
          SELECT o.code, o.nav, o.nav_date, last.trade_date td,last.xmin AS version
            FROM jsonb_array_elements_text($2::jsonb) c
            JOIN jkc_ingest_nav_order o ON o.code=c.value AND o.batch_id=$1
            JOIN LATERAL (
              SELECT d.trade_date,d.xmin,d.nav_date FROM fund_daily d
               WHERE d.code=o.code AND d.trade_date>o.nav_date AND d.trade_date<=$3::date
                 AND )"+dated_trade_sql+R"(
               ORDER BY d.trade_date DESC LIMIT 1
            ) last ON true
            WHERE (last.nav_date IS NULL OR last.nav_date<=o.nav_date)
              AND NOT EXISTS (SELECT FROM fund_daily n WHERE n.code=o.code AND n.trade_date>o.nav_date
               AND n.trade_date<=last.trade_date AND n.nav_date=n.trade_date AND n.nav_type='confirmed'
               AND n.nav>0 AND n.nav<'Infinity'::numeric)
        )
        UPDATE fund_daily d SET nav=o.nav,nav_date=o.nav_date,nav_type='confirmed',nav_source='lsjz',
           premium_rate=round((d.close-o.nav)/o.nav*100,4),updated_at=clock_timestamp()
        FROM eligible o WHERE d.code=o.code AND d.trade_date=o.td AND d.xmin=o.version
          AND (d.nav,d.nav_date,d.nav_type,d.nav_source,d.premium_rate) IS DISTINCT FROM
              (o.nav,o.nav_date,'confirmed'::varchar,'lsjz'::varchar,round((d.close-o.nav)/o.nav*100,4))
    )",{p[0],p[1],j.day});
    db.exec(R"(
        WITH data AS (
          SELECT o.*, jsonb_build_object('nav',o.nav,'purchase_status',o.purchase_status,
            'redeem_status',o.redeem_status,'nav_change_pct',o.nav_change_pct) AS value
          FROM jsonb_array_elements_text($2::jsonb) c JOIN jkc_ingest_nav_order o ON o.code=c.value
          WHERE o.batch_id=$1
        )
        INSERT INTO jkc_ingest_fact(day,kind,code,source,observed_at,quality,unit,batch_id,digest,value,prior_id)
        SELECT d.nav_date,'nav',d.code,'lsjz',d.observed_at,'confirmed','CNY/share;pct',d.batch_id,d.sha256,d.value,old.id
        FROM data d LEFT JOIN LATERAL (
            SELECT id,value FROM jkc_ingest_fact f WHERE f.kind='nav' AND f.day=d.nav_date AND f.code=d.code
            ORDER BY id DESC LIMIT 1
        ) old ON true WHERE old.value IS DISTINCT FROM d.value
    )",p);
    db.exec(R"(
        INSERT INTO fund_fee(code,purchase_status,redeem_status,fetched_at)
        SELECT d.code,NULLIF(d.purchase_status,'unknown'),NULLIF(d.redeem_status,'unknown'),d.observed_at
          FROM jsonb_array_elements_text($2::jsonb) c
          JOIN jkc_ingest_nav_order d ON d.code=c.value AND d.batch_id=$1
          WHERE (d.purchase_status<>'unknown' OR d.redeem_status<>'unknown')
           AND NOT EXISTS(SELECT FROM fund_daily n WHERE n.code=d.code AND n.trade_date>d.nav_date
                AND n.nav_date=n.trade_date AND n.nav_type='confirmed' AND n.nav>0)
        ON CONFLICT(code) DO UPDATE SET
            purchase_status=coalesce(excluded.purchase_status,fund_fee.purchase_status),
            redeem_status=coalesce(excluded.redeem_status,fund_fee.redeem_status),fetched_at=excluded.fetched_at
        WHERE (fund_fee.fetched_at IS NULL OR fund_fee.fetched_at<=excluded.fetched_at)
          AND ((excluded.purchase_status IS NOT NULL AND fund_fee.purchase_status IS DISTINCT FROM excluded.purchase_status)
            OR (excluded.redeem_status IS NOT NULL AND fund_fee.redeem_status IS DISTINCT FROM excluded.redeem_status))
    )",p);
    return {{"accepted",accepted.size()},{"written",changed.affected()},{"synced",synced.affected()}};
}

Outcome run_nav(Context& ctx,const Job& j) {
    std::vector<string> codes;
    std::size_t total=0;
    {
        auto db=ctx.pool.acquire();
        auto result=db.exec(R"(
            SELECT DISTINCT f.code,EXISTS(SELECT FROM jkc_ingest_nav_order n WHERE n.code=f.code AND n.schedule_epoch=$1) AS done
             FROM fund_category f WHERE category IN ('LOF','ETF','QDII') ORDER BY f.code
        )",{std::to_string(midnight(j.day)+j.slot)});
        total=result.size();
        ensure(total>0 && total<=10000,"nav_roster");
        for (std::size_t i=0;i<total;++i) if (result.get(i,"done")!="t") {
            auto c=result.get(i,"code"); ensure(valid_code(c),"invalid_code");
            codes.push_back(c);
        }
    }
    std::size_t late=0,late_failed_batches=0,accepted=0,written=0,synced=0,empty=0,failed=0,unattempted=0;
    Readers readers(std::min<std::size_t>(10,codes.size()));
    for (std::size_t start=0;start<codes.size();start+=100) {
        if (ctx.source.blocked(Feed::nav,ctx.now())) {unattempted+=codes.size()-start;break;}
        if (ctx.stopping()) throw FeedError("stopping");
        std::vector<string> errors(std::min<std::size_t>(100,codes.size()-start));
        std::vector<Json> data(errors.size()),prior(errors.size(),Json::array());
        readers.run([&](std::size_t worker) {
                for (std::size_t i=worker;i<data.size();i+=10) {
                    if (ctx.stopping() || ctx.source.blocked(Feed::nav,ctx.now())) return;
                    try {
                        if (i>=10 || start) ctx.source.pause(200);
                        const auto& c=codes[start+i];
                        auto raw=ctx.fetch(j,Feed::nav,c,12000);
                        data[i]=nav_page(raw,c,j.day,&prior[i]);
                        data[i]["observed_at"]=iso_time(ctx.now());
                    } catch (const FeedError& e) {errors[i]=e.what();}
                      catch (const std::exception&) {errors[i]="structure";}
                }
        });
        if (ctx.stopping()) throw FeedError("stopping");
        auto db=ctx.pool.acquire();
        Transaction tx(db);
        fence(db,j,ctx.now());
        Json items=Json::array(),earlier=Json::array();
        for (std::size_t i=0;i<data.size();++i) {
            if (errors[i].empty() && data[i].is_null()) ++unattempted;
            else if (errors[i].empty()) {
                items.push_back(data[i]);
                for (const auto& row:prior[i]) earlier.push_back(row);
            }
            else {
                ++failed;
                empty+=errors[i]=="empty";
                issue(db,j,codes[start+i],"lsjz",errors[i]);
            }
        }
        bool supplement=false;
        if (!items.empty()) {
            auto result=save_nav(db,j,items);
            supplement=!earlier.empty() && result.at("accepted")!=0;
            accepted+=result.at("accepted").get<std::size_t>();
            written+=result.at("written").get<std::size_t>();
            synced+=result.at("synced").get<std::size_t>();
            db.exec(R"(
                UPDATE jkc_ingest_issue i SET resolved_at=clock_timestamp()
                 WHERE kind='nav' AND day=$1 AND resolved_at IS NULL
                   AND code IN (SELECT v->>'code' FROM jsonb_array_elements($2::jsonb) v)
            )",{j.day,items.dump()});
        }
        fence(db,j,ctx.now());
        tx.commit();
        // Auxiliary evidence cannot roll back primary NAV. On a DB fault
        // the next ordinary poll may observe it again with its own timestamp.
        if (supplement) {
            try {
                Transaction evidence(db);
                limit_waits(db,800,100);
                fence(db,j,ctx.now());
                if (db.exec("SELECT pg_try_advisory_xact_lock(1882,1228) AS held").get(0,"held")!="t") {
                    ++late_failed_batches;
                    continue;
                }
                auto added=capture_late(db,j,earlier);
                fence(db,j,ctx.now());
                evidence.commit();
                late+=added;
            } catch (const DbError&) {
                ++late_failed_batches;
            }
        }
    }
    bool blocked=ctx.source.blocked(Feed::nav,ctx.now());
    return {failed || unattempted || late_failed_batches?"partial":"complete",{{"requested",total},{"already_committed",total-codes.size()},
        {"late_observations",late},{"late_failed_batches",late_failed_batches},{"accepted",accepted},{"written",written},{"synced",synced},{"empty",empty},{"failed",failed},
        {"blocked_sources",int(blocked)},{"unattempted",unattempted}},
        bool(failed && !blocked && j.attempt<2)};
}
} // namespace jkc::ingest
