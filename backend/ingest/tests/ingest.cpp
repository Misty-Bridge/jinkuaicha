#include "jkc/ingest/info.hpp"
#include "jkc/ingest/readers.hpp"
#include "jkc/ingest/worker.hpp"
#include "jkc/ingest/estimate.hpp"
#include "jkc/ingest/history.hpp"
#include "jkc/ingest/nav.hpp"
#include "jkc/ingest/realtime.hpp"
#include "jkc/ingest/queue.hpp"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string_view>
using namespace jkc;
using namespace jkc::ingest;

namespace {
int checks = 0;
void check(bool ok, const char* detail) {
    if (!ok) throw std::runtime_error(detail);
    ++checks;
}
template<class Fn>
void rejects(Fn&& fn, const char* detail) {
    try { fn(); } catch (const std::exception&) { ++checks; return; }
    throw std::runtime_error(detail);
}
#include "estimate.inc"
#include "turnover.inc"
#include "recovery.inc"
void unit() {
    estimate_unit();
    turnover_unit();
    {
        Readers workers(3);
        std::array<std::thread::id,3> ids;
        workers.run([&](auto i){ids[i]=std::this_thread::get_id();});
        rejects([&]{workers.run([](auto i){if (i==1) throw FeedError("timeout");});},"reader errors propagate");
        std::atomic<int> reused=0;
        for (int wave=0;wave<25;++wave)
            workers.run([&](auto i){if(ids[i]==std::this_thread::get_id()) ++reused;});
        check(reused==75,"bounded readers retained and usable after failure");
    }
    const std::string d = "2026-12-28";
    auto day = midnight(d);
    check(parse_slow_summary("2026-12-28T08:00:00+08:00\t210\t200\t40\t29999.99\t1",day+at(8,10))["slow_ok"]==true,
         "maintenance summary");
    check(parse_slow_summary("2026-12-28T08:00:00\t201\t201\t1\t30000",day+at(8,10))["slow_ok"]==false,
         "maintenance thresholds");
    rejects([&]{parse_slow_summary("not a valid summary",day);},"invalid summary");
    check(day_of(day-1)=="2026-12-27" && second_of(day-1)==86399,"Beijing");
    check(quote_time("20261228130000")==day+at(13),"QT time");
    check(parse_time(iso_time(day+at(11,30)))==day+at(11,30),"roundtrip");
    rejects([]{quote_time("20260230130000");},"invalid date");
    rejects([]{parse_time("2026-12-28T13:00:00+00:00");},"wrong offset");
    check(quote_source_window(at(15,10)) && !quote_source_window(at(15,10,1)),"exclusive close cutoff");
    check(!quote_source_window(at(12)) && quote_source_window(at(11,30)),"lunch");
    check(!meets95(0,0) && !meets95(18,19) && meets95(19,20) && !meets95(2002,2125),"95% integer");
    auto plans = plan_day(d,true);
    auto n = [&](auto kind) {
        return std::count_if(plans.begin(),plans.end(),[&](const Plan& p){return p.kind==kind;});
    };
    check(n("realtime")==52 && n("estimate")==146 && n("save_estimate")==1 && n("nav")==12,"cadence");
    check(n("roster")==2,"pre-open and post-close board comparison");
    check(n("info")==1 && n("history")==1 && n("zero")==2 && n("scan")==1,"Monday");
    for (auto& p : plans) {
        if (p.kind=="realtime" && (p.slot==at(13) || p.slot==at(15)))
            check(p.due>day+p.slot && p.deadline==day+p.slot+300,"delay at transition");
        if (p.kind=="archive") check(p.due==day+86400+at(8,30),"archive next morning");
    }
    plans=plan_day(d,std::nullopt);
    check(!n("realtime") && !n("estimate") && n("nav")==12,"unknown calendar");
    auto page=info_rotation({"510003","510002","510005","510004","510001"},
                             "510003",{"510001"},{"510003","510005"},4);
    check(page.size()==4 && page[0].lane=="priority" && page[1].lane=="retry"
        && page[2].code=="510004" && page[3].code=="510005","reserved rotation");
    const std::string fixture="<table><tr><th>基金代码</th><td>510001（主代码）<th>基金全称</th>"
        "<td>合成交易型开放式指数证券投资基金</td></tr><tr><th>成立日期/规模</th><td>2026年01月10日</td></tr></table>";
    auto tiered=parse_fee("申购费率<table><tbody><tr><td>小于50万元</td><td><strike>1%</strike>|0.10%</td></tr>"
        "<tr><td>大于等于50万元</td><td>每笔1000元</td></tr></tbody></table>"
        "赎回费率<table><tbody><tr><td>小于7天</td><td>1.50%</td></tr>"
        "<tr><td>大于等于7天</td><td>0.00%</td></tr></tbody></table>");
    check(!tiered.contains("purchase_fee_rate") && !tiered.contains("redemption_fee_rate") &&
        tiered.at("purchase_fee_terms").at(1)["per_order_cny"]==1000 &&
        tiered.at("redemption_fee_terms").at(1)["percent"]==0,"tiered charges are not one rate");
    auto info=parse_basic("510001","ETF",fixture);
    check(info.code=="510001" && info.raw_hash.size()==64 && !info.fields.contains("上市日期"),"identity");
    rejects([&]{parse_basic("510002","ETF",fixture);},"wrong code");
    rejects([&]{parse_basic("510001","LOF",fixture);},"wrong category");
    rejects([&]{parse_basic("510001","ETF",fixture+fixture);},"duplicated page");
}
struct Fixture : Source {
    std::map<Feed,int> calls;
    bool fail_fee=true;
    std::string get(Feed feed,std::string_view key,int) override {
        ++calls[feed];
        if (feed==Feed::basic) {
            if (key=="510010") throw std::runtime_error("existing fetched");
            return "<table><tr><th>基金代码</th><td>"+std::string(key)+"<th>基金全称</th>"
                "<td>合成交易型开放式指数证券投资基金</td></tr><tr><th>成立日期/规模</th><td>2026年01月10日</td></tr></table>";
        }
        if (feed==Feed::fee) {
            if (fail_fee && key=="510011") throw FeedError("timeout");
            return "<title>合成("+std::string(key)+")基金费率</title>"
                   "<table><tr><td>日累计申购限额</td><td>1.2万元</td></tr></table>"
                   "申购费率<table><tbody><tr><td><strike>0.8%</strike>0.2%</td></tr></tbody></table>"
                   "赎回费率<table><tbody><tr><td>0.5%</td></tr></tbody></table>";
        }
        if (feed==Feed::holdings)
            return R"(var apidata={content:"<a href='https://fund.eastmoney.com/)"+std::string(key)+
                   R"(.html'>样本</a>2026年第2季度<table><tr><td>1</td><td>600001</td><td>合成</td><td>0</td><td>0</td><td>0</td><td>2.6%</td></tr></table>",arryear:[]})";
        throw FeedError("unexpected_fixture");
    }
    void pause(int) override {}
};
void info_test(Pool& pool,Pool& setup,Second day) {
    Fixture fixture;
    auto now=day+at(9);
    Queue q(pool);
    Context ctx{pool,fixture,[&]{return now;}};
    {
        auto db=setup.acquire();
        db.exec("INSERT INTO fund_category VALUES ('510010','ETF'),('510011','ETF')");
        db.exec("UPDATE fund_info SET fund_type='固有类别', listing_date='2025-01-01' WHERE code='510010'");
        check(db.exec("SELECT FROM jkc_ingest_job WHERE kind='repair' AND day=$1 AND slot=0",
                      {day_of(day)}).size()==1,"deferred repair is scheduled once");
        db.exec("UPDATE jkc_ingest_job SET state='expired' WHERE kind NOT IN ('repair','info')");
    }
    auto inspected=inspect_info(pool,day_of(day),{"510010","510011"});
    check(inspected["existing"]==Json::array({"510010"}) && inspected["missing"]==Json::array({"510011"}),"read only inspection");
    auto j=q.claim("general",now);
    check(j && j->kind=="repair","repair queue");
    auto skip=run_info(ctx,*j);
    check(fixture.calls.empty() && skip.counts["n"]==0,"already present skipped");
    q.finish(*j,now,skip);
    j=q.claim("general",now);
    check(j && j->kind=="info","rotation queue");
    auto r=run_info(ctx,*j);
    check(r.state=="partial" && r.counts["failed"]==1 && r.counts["basic"]==1 && r.counts["existing"]==1,"independent receipts");
    q.finish(*j,now,r);
    fixture.fail_fee=false;
    now+=120;
    Queue after_restart(pool);
    j=after_restart.claim("general",now);
    check(j && j->attempt==2,"retry info");
    auto retry=run_info(ctx,*j);
    check(retry.state=="complete" && fixture.calls[Feed::basic]==1 && fixture.calls[Feed::holdings]==2
          && fixture.calls[Feed::fee]==3,"only retry failed source");
    after_restart.finish(*j,now,retry);
    auto db=pool.acquire();
    check(!db.exec("SELECT FROM fund_info WHERE code='510010' AND name='合成基金' AND fund_type='固有类别' AND listing_date='2025-01-01'").empty(),"existing unchanged");
    check(!db.exec("SELECT FROM fund_info JOIN jkc_ingest_listing USING(code) WHERE code='510011' AND listing_date IS NULL AND listed_on IS NULL AND inception_date='2026-01-10' AND redeem_days IS NULL AND qdii_quota_status IS NULL").empty(),"inception not listing");
    check(!db.exec("SELECT FROM fund_fee WHERE code='510011' AND purchase_limit=12000 AND purchase_fee_rate=0.2").empty(),"verified charge");
    check(db.exec("SELECT FROM fund_asset_map m JOIN asset_master a ON a.code=m.asset_code WHERE m.asset_code='600001' AND market='SH' AND m.report_date='2026-06-30' AND m.weight=2.6").size()==2,"verified mapping fanout");
    check(db.exec("SELECT FROM jkc_ingest_fact WHERE code='510011' AND kind IN ('basic','fee','holdings') AND digest ~ '^[a-f0-9]{64}$'").size()==3,"public lineage");
    check(!db.exec("SELECT FROM fund_holdings WHERE code='510011' AND report_date='2026-06-30' AND quarter='2026Q2'").empty(),"verified quarter");
}
struct Quotes : Source {
    std::string stamp;
    int calls=0;
    int weak=0;
    bool missing=false;
    std::string get(Feed f,std::string_view symbols,int) override {
        if (f!=Feed::quote) throw FeedError("unexpected");
        ++calls;
        std::string bytes;
        int i=0;
        for (auto symbol:split(symbols,',')) {
            std::vector<std::string> v(50);
            v[1]="合成基金";
            v[2]=std::string(symbol.substr(2));
            v[3]="1.236";v[4]="1.236";v[6]=i<weak?"0":"57";
            v[37]=i<weak?"0":"2.1201";v[30]=stamp;v[32]="0";
            if (missing && !i) {v[6]=""; v[37]="";}
            if (symbol=="sz160003") {v[35]="1.236/57/7012.36";v[37]="1";}
            bytes+="v_"+std::string(symbol)+"=\"";
            for(std::size_t n=0;n<v.size();++n) bytes+=(n?"~":"")+v[n];
            bytes+="\";\n";
            ++i;
        }
        return bytes;
    }
    void pause(int) override {}
};
void realtime_test(Pool& pool,Pool& setup,Second day) {
    auto now=day+at(12,59);
    Quotes quotes;
    Context ctx{pool,quotes,[&]{return now;}};
    Queue q(pool);
    {auto db=setup.acquire();
        db.exec("INSERT INTO trade_calendar SELECT d::date,extract(isodow FROM d)<=5 FROM generate_series('2026-12-21'::date,'2026-12-27'::date,'1 day') d");
        db.exec("INSERT INTO fund_category SELECT (160000+i)::text,'LOF' FROM generate_series(1,18) i");
        db.exec("INSERT INTO fund_daily(code,trade_date,close,volume,data_source) SELECT code,'2026-12-28',1.236,57,'tencent_kline' FROM fund_category");
        db.exec("UPDATE jkc_ingest_job SET state='ready' WHERE day='2026-12-29' AND kind='realtime'");
    }
    q.seed(now);
    now=day+at(13,0,20);
    auto j=q.claim("realtime",now);
    check(j && j->slot==at(13),"live transition");
    quotes.stamp="20261229113000";
    auto r=run_realtime(ctx,*j);
    check(r.retry && r.counts.at("valid_active")==0 && r.counts.at("published")==0,"13:00 source cannot be morning");
    q.finish(*j,now,r);
    now+=25;
    j=q.claim("realtime",now);
    quotes.stamp="20261229130040";
    auto ok=run_realtime(ctx,*j);
    check(ok.state=="complete" && ok.counts.at("published")==20 && quotes.calls==2,"13:00 fresh retry");
    q.finish(*j,now,ok);
    now=day+at(15,0,20);
    j=q.claim("realtime",now);
    quotes.stamp="20261229145959";
    auto boundary=run_realtime(ctx,*j);
    check(boundary.retry && boundary.counts.at("valid_active")==0,"no forged close");
    q.finish(*j,now,boundary);
    now+=25;
    j=q.claim("realtime",now);
    quotes.stamp="20261229150003";
    quotes.weak=1;
    quotes.missing=true;
    auto close=run_realtime(ctx,*j);
    check(close.state=="complete" && close.counts.at("tradable_active")==19,"95% precise close");
    q.finish(*j,now,close);
    {auto db=pool.acquire();
        auto row=db.exec("SELECT quotes FROM jkc_ingest_quote WHERE phase='closing'").json(0,"quotes");
        check(row["160001"]["volume"].is_null() && row["160001"]["is_suspended"].is_null(),"quantity absent not zero");
        check(row["160002"]["realtime_amount"]==21201 && row["160002"]["volume"]==57,"wan to CNY, lots");
        check(row["160003"]["realtime_amount"]==7012.36 &&
              row["160003"]["amount_source"]=="qt_35_cny" && row["160003"]["amount_37_wan"]=="1",
              "exact amount and coarser source retained on published quote");
        check(close.counts["raw_retained"]==1 && close.counts["raw_skipped"]==0,"accepted closing bytes only");
        check(db.exec(R"(
           SELECT FROM jkc_ingest_original r JOIN jkc_ingest_quote q USING(day)
            WHERE r.source='tencent_quote' AND r.source_version='qt-v1' AND q.phase='closing'
              AND r.sha256=encode(sha256(r.body),'hex') AND r.sha256=q.meta#>>'{original,parts,0,sha256}'
              AND r.captured_at=(q.meta#>>'{original,parts,0,captured_at}')::timestamptz
        )").size()==1,"read back exact close bytes and acquisition time");
        check(db.exec("SELECT FROM jkc_ingest_original WHERE source='tencent_quote'").size()==1,
            "intraday and preclose rejection did not retain closing proof");
    }
    now=day+at(15,5,1);
    j=q.claim("realtime",now);
    quotes.weak=0;
    quotes.missing=false;
    quotes.stamp="20261229150500";
    ok=run_realtime(ctx,*j);
    check(ok.state=="complete" && ok.counts["tradable_active"]==20,"all traded at 15:05");
    q.finish(*j,now,ok);
    now=day+at(15,10);
    j=q.claim("realtime",now);
    quotes.stamp="20261229151000";
    quotes.weak=1;
    auto late=run_realtime(ctx,*j);
    check(late.state=="retained" && late.counts["reason"]=="closing_loss" && late.counts["published"]==0,"protect prior close");
    q.finish(*j,now,late);
    now+=8;
    j=q.claim("realtime",now);
    quotes.stamp="20261229151001";
    auto stale=run_realtime(ctx,*j);
    check(stale.state=="retained" && stale.counts["valid_active"]==0,"no post-window data");
    q.finish(*j,now,stale);
    {auto db=pool.acquire();
        check(db.exec("SELECT batch_id FROM jkc_ingest_quote WHERE phase='closing'").get(0,"batch_id")==ok.counts["batch_id"].get<std::string>(),"old close preserved");
    }
}
Json sample_history() {
    return Json::parse(R"({"code":0,"data":{"sz160001":{"day":[["2026-12-28","1.201","1.236","1.25","1.2","57.000"]]}}})");
}
Json sample_official(bool control) {
    Json s=Json::parse(R"({"code":"0","datetime":"2026-12-29 15:00","data":{"code":"160001","marketTime":"2026-12-29 15:00:00","name":"样本甲","open":null,"high":null,"low":null,"close":"1.236","now":null,"amount":0,"volume":null}})");
    if (control) s["data"].update(Json::parse(R"({"code":"160002","name":"样本乙","open":"1.230","high":"1.240","low":"1.220","now":"1.236","amount":21201,"volume":57})"));
    return s;
}
Json sample_extra(Second day) {
    Json s=Json::parse(R"({"rc":0,"data":{"total":2,"diff":[{"f12":"160001","f13":0,"f14":"样本甲","f297":20261229,"f5":0,"f6":0,"f2":0},{"f12":"160002","f13":0,"f14":"样本乙","f297":20261229,"f5":57,"f6":21201,"f2":1236}]}})");
    for (auto& row:s["data"]["diff"]) row["f124"]=day+at(15,32);
    return s;
}
void zero_test(Pool& pool,Pool& setup,Second day) {
    const auto date=day_of(day);
    std::string id;
    {
        auto db=setup.acquire();
        db.exec("INSERT INTO fund_info(code,name,market) VALUES ('160001','样本甲','SZ'),('160002','样本乙','SZ')");
        db.exec("INSERT INTO fund_daily(code,trade_date,nav_date,nav,nav_type,nav_source,suspension_status)"
                " VALUES('160001',$1,$1,1.234,'confirmed','lsjz','trading')",{date});
        auto row=db.exec("SELECT to_jsonb(d) AS v FROM fund_daily d WHERE code='160001' AND trade_date=$1",{date}).json(0,"v");
        check(zero_shape(row,date),"pure NAV admissible for corroboration only");
        for (auto k:{"volume","amount","open","close","high","low","turnover_rate","premium_rate",
                    "change_pct","float_share","total_share","data_source","fetch_batch_id"}) {
            auto bad=row; bad[k]=0;
            check(!zero_shape(bad,date),"single field conflict");
        }
        for (auto k:{"nav_source","nav_type","nav_date","nav","suspension_status"}) {
            auto bad=row; bad[k]="suspended";
            check(!zero_shape(bad,date),"explicit state conflict");
        }
        auto v=db.exec("SELECT quotes,meta,batch_id FROM jkc_ingest_quote WHERE day=$1 AND phase='closing'",{date});
        id=v.get(0,"batch_id");
        auto qs=v.json(0,"quotes"), m=v.json(0,"meta");
        qs["160001"].update(Json::parse(R"({"volume":0,"realtime_amount":0,"is_suspended":null,"suspension_status":"unknown"})"));
        m["tradable_active"]=19;
        db.exec("UPDATE jkc_ingest_quote SET quotes=$1,meta=$2 WHERE day=$3 AND phase='closing'",{qs.dump(),m.dump(),date});
    }
    Json packet={{"v",1},{"day",date},{"batch_id",id},{"records",Json::array()}};
    auto add=[&](std::string source,std::string unit,std::string code,const Json& body) {
        packet["records"].push_back({{"source",source},{"unit",unit},{"code",code},{"market","SZ"},
            {"at",iso_time(day+at(21))},{"body",body.dump()},{"sha256",sha256(body.dump())}});
    };
    auto as_preview=[&]{return verify_import(pool,date,packet.dump(),std::nullopt);};
    add("tencent_kline","lots/price_CNY","160001",sample_history());
    check(as_preview()["admissible"]==0,"missing bar cannot prove zero");
    add("szse","lots/CNY","160001",sample_official(false));
    add("szse","lots/CNY","160002",sample_official(true));
    check(as_preview()["admissible"]==0,"SZ null volume needs another source");
    add("eastmoney","lots/CNY/price_milli","160001",sample_extra(day));
    check(as_preview()["admissible"]==0,"missing paired control");
    add("eastmoney","lots/CNY/price_milli","160002",sample_extra(day));
    auto preview=as_preview();
    check(preview["admissible"]==1 && preview["remaining"]==0,"paired sources verify");
    auto good=packet;
    packet["records"][0]["at"]=iso_time(day-3600);
    rejects(as_preview,"different collection day");
    packet=good;packet["records"][0]["unit"]="shares/CNY";
    rejects(as_preview,"unit mismatch");
    packet=good;packet["records"][0]["body"]="{}";
    rejects(as_preview,"digest mismatch");
    packet=good;
    rejects([&]{verify_import(pool,date,packet.dump(),"incorrect");},"apply gate");
    {auto db=pool.acquire();check(db.exec("SELECT FROM jkc_ingest_zero").empty(),"no preview writes");}
    auto accepted=verify_import(pool,date,packet.dump(),preview["digest"].get<std::string>());
    check(accepted["applied"]==true && as_preview()["verified_prior"]==1,"proof restart");
    {auto db=setup.acquire();
        db.exec("UPDATE jkc_ingest_original SET body=convert_to('{}','UTF8') WHERE day=$1 AND source='tencent_kline'",{date});
        rejects(as_preview,"modified public source cannot be replayed");
        db.exec("UPDATE jkc_ingest_original SET body=convert_to($2::text,'UTF8') WHERE day=$1 AND source='tencent_kline'",
                {date,sample_history().dump()});
    }
    {auto db=pool.acquire();
        check(!db.exec("SELECT FROM fund_daily WHERE code='160001' AND trade_date=$1 AND suspension_status='trading' AND volume IS NULL",{date}).empty(),"proof import does not write daily");
    }
}
void holiday_nav(Pool& pool,Pool& setup) {
    struct Pages final : Source {
        std::string day="2026-12-31",prior="1.11";
        std::atomic<int> calls=0;
        std::string get(Feed kind,std::string_view key,int) override {
            ++calls;
            if (kind!=Feed::nav) throw FeedError("fixture");
            auto published=key=="190003" && day=="2026-12-31" ? "2026-12-30" : day;
            auto rows=Json::array({{{"FSRQ",published},{"DWJZ","1.23"}}});
            if (day=="2027-01-04") {
                rows.push_back({{"FSRQ","2026-12-31"},{"DWJZ",prior}});
                rows.push_back({{"FSRQ","2027-01-01"},{"DWJZ","1.21"}});
            }
            return Json({{"ErrCode",0},{"Data",{{"FCODE",key},{"LSJZList",rows}}}}).dump();
        }
        void pause(int) override {}
    } pages;
    auto db=setup.acquire();
    db.exec("DELETE FROM fund_category");
    db.exec("INSERT INTO fund_category VALUES ('190001','ETF'),('190002','ETF'),('190002','QDII'),('190003','LOF')");
    db.exec("INSERT INTO trade_calendar SELECT date '2026-12-31'+n,n IN (0,4) FROM generate_series(0,4) n");
    db.exec("INSERT INTO fund_daily(code,trade_date) VALUES ('190003','2026-12-31'),('190003','2027-01-01')");
    Queue queue(pool);
    auto poll=[&](std::string day,int h,int n,int late,int failures=0) {
        auto now=midnight(day)+at(h);
        Context ctx{pool,pages,[&]{return now;}};
        db.exec("INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget) "
                "VALUES ('nav',$1,$2,to_timestamp($3::bigint),to_timestamp($3::bigint+6900),3)",
                {day,std::to_string(at(h)),std::to_string(now)});
        auto job=queue.claim("nav",now);
        check(job && job->day==day,"nav holiday claim");
        pages.calls=0;
        auto r=run_nav(ctx,*job);
        check(r.state==(failures?"partial":"complete") && r.counts["late_failed_batches"]==failures && pages.calls==n &&
              r.counts["late_observations"]==late,"holiday roster and late receipts");
        auto restored=run_nav(ctx,*job);
        check(pages.calls==n && restored.counts["already_committed"]==n,"restart skips committed batch");
        queue.finish(*job,now,r);
    };
    poll("2027-01-01",20,3,0);
    poll("2027-01-01",22,3,0);
    pages.day="2027-01-04";
    db.exec("ALTER TABLE jkc_ingest_fact ADD CONSTRAINT qa_no_extra CHECK(kind<>'nav_late') NOT VALID");
    poll(pages.day,0,3,0,1);
    check(db.exec("SELECT FROM fund_daily WHERE trade_date='2027-01-04' AND nav_date=trade_date AND nav=1.23").size()==3,
          "late insert failure did not lose current NAV");
    db.exec("ALTER TABLE jkc_ingest_fact DROP CONSTRAINT qa_no_extra");
    poll(pages.day,2,3,1);
    pages.prior="1.12";
    poll(pages.day,4,3,1);
    poll(pages.day,6,3,0);
    check(db.exec("SELECT FROM jkc_ingest_fact WHERE kind='nav_late'").size()==2,"no spurious late rows");
    check(db.exec("SELECT FROM jkc_ingest_fact n JOIN jkc_ingest_fact p ON n.prior_id=p.id "
                  "WHERE n.kind='nav_late' AND n.code='190003' AND n.day='2026-12-31' "
                  "AND n.observed_at='2027-01-04T04:00:00+08:00' AND n.digest<>p.digest "
                  "AND p.observed_at='2027-01-04T02:00:00+08:00' "
                  "AND n.value->>'nav'='1.12' AND p.value->>'nav'='1.11'").size()==1,"real receipt and correction");
    check(db.exec("SELECT FROM fund_daily WHERE code='190003' AND trade_date='2026-12-31' AND nav IS NULL").size()==1,
          "late receipt preserves historical preimage");
}

void nav_test(Pool& pool,Second day) {
    Job j;
    j.kind="nav"; j.id=721; j.day=day_of(day); j.attempt=1;
    j.slot=at(20);j.due=day+j.slot;j.deadline=j.due+3600;
    auto sample=Json::parse(R"({"ErrCode":0,"Data":{"LSJZList":[
        {"FCODE":"510015","FSRQ":"2026-12-27","DWJZ":"1.2","SGZT":"暂停"},
        {"FCODE":"510015","FSRQ":"2026-12-28","DWJZ":"1.2345","SGZT":"限制大额申购","SHZT":"开放"}]}})");
    auto read=[&](const Json& v) {
        auto row=parse_nav(v.dump(),"510015",j.day);
        row["observed_at"]=iso_time(j.due+10);
        return row;
    };
    auto growth=sample;
    growth["Data"]["LSJZList"][1]["JZZZL"]="0.63";
    check(read(growth)["nav_change_pct"]==.63,"published LSJZ growth");
    growth["Data"]["LSJZList"][1]["RZZL"]="0.83";
    rejects([&]{read(growth);},"conflicting growth fields");
    auto row=read(sample);
    check(row["nav_date"]=="2026-12-28" && row["purchase_status"]=="restricted","newest dated observation");
    for (auto mutation:{R"({"FCODE":"510016"})",R"({"FSRQ":"2026-12-30"})",R"({"DWJZ":"1.23456"})",R"({"FSRQ":"2026-12-27"})"}) {
        auto copy=sample;copy["Data"]["LSJZList"][1].update(Json::parse(mutation));
        rejects([&]{read(copy);},"invalid nav source");
    }
    rejects([&]{strict_json(R"({"a":1,"a":2})");},"duplicate key");
    auto db=pool.acquire();
    check(!db.exec("SELECT FROM information_schema.columns WHERE table_name='fund_daily' AND column_name='suspension_status' AND column_default LIKE '%trading%'").empty(),"legacy trading default");
    db.exec("INSERT INTO fund_daily(code,trade_date,close,volume,data_source) VALUES('510015','2026-12-29',1.2345,100,'tencent_kline')");
    auto write=[&](const Json& data) {
        Transaction tx(db);auto out=save_nav(db,j,Json::array({data}));tx.commit();return out;
    };
    auto committed=write(row);
    check(committed["written"]==1 && committed["synced"]==1,"nav insert and realignment");
    check(!db.exec("SELECT FROM fund_daily WHERE code='510015' AND trade_date='2026-12-28' AND suspension_status='unknown' AND close IS NULL AND premium_rate IS NULL").empty(),"explicit unknown despite legacy default");
    check(!db.exec("SELECT FROM fund_daily WHERE code='510015' AND trade_date='2026-12-29' AND suspension_status='trading' AND premium_rate=0 AND nav_date='2026-12-28'").empty(),"zero premium real trade preserved");
    check(write(row)["accepted"]==0,"nav idempotence");
    auto old=j;
    j.id=722;j.slot=at(22);j.due=day+j.slot;j.deadline=j.due+3600;
    sample["Data"]["LSJZList"][1]["DWJZ"]="1.2";
    check(write(read(sample))["written"]==1,"correction");
    j=old;
    check(write(row)["accepted"]==0,"stale same-day re-delivery rejected");
    check(!db.exec("SELECT FROM fund_daily WHERE code='510015' AND trade_date='2026-12-29' AND nav=1.2 AND premium_rate=2.875").empty(),"corrected premium");
    check(db.exec("SELECT FROM jkc_ingest_fact WHERE kind='nav' AND code='510015'").size()==2,"append-only corrections");
}
struct ScanFixture : Source {
    bool broken_sz=false, broken_sh=false, malformed=false, exhausted=false;
    int probes=0, pages=0;
    std::string get(Feed f,std::string_view key,int) override {
        if (f==Feed::scan_sz && pages) {
            bool tail=key=="2";
            Json meta={{"recordcount",tail && pages==3?22:21},{"pagecount",2},{"pagesize",20},
                {"pageno",tail && pages!=2?2:1},{"subname",tail && pages==4?"2026-12-24":"2026-12-25"}};
            Json data=Json::array();
            for (int i=0;i<(tail?1:20);++i) {
                auto code=std::to_string(tail?169799:159700+i);
                auto ref=tail && pages==5?"169798":code;
                data.push_back({{"sys_key","?code="+code},{"jjlb",tail?"LOF":"ETF"},
                    {"ssrq",tail && pages==6?"2026-09-08":"2026-09-07"},{"jjjcurl","?stock="+ref}});
            }
            return Json::array({Json{{"metadata",meta},{"data",data}}}).dump();
        }
        if (f==Feed::scan_sz) return broken_sz ?
            R"([{"metadata":{"recordcount":1,"pagecount":1},"data":[{"sys_key":"?code=1599888","jjlb":"ETF"}]}])":
            R"([{"metadata":{"recordcount":"2","pagecount":1},"data":[{"sys_key":"?code=159988","jjlb":"ETF","ssrq":"2026-09-01"},{"sys_key":"?code=169988","jjlb":"LOF"}]}])";
        if (f==Feed::scan_sh || f==Feed::scan_sh_alt) return broken_sh ?
            R"({"rc":0,"data":{"total":101,"diff":[{"f12":"501988","f14":"合成LOF"}]}})":
            R"({"rc":0,"data":{"total":1,"diff":[{"f12":"501988","f14":"合成LOF"}]}})";
        if (f!=Feed::probe) throw FeedError("unexpected");
        ++probes;
        if (exhausted) throw FeedError("timeout");
        if (key.find("sh581988")!=std::string_view::npos) {
            if (malformed) return "v_sz581988=\"wrong\";";
            Quotes quotes;
            quotes.stamp="20261225150000";
            return quotes.get(Feed::quote,"sh581988",1);
        }
        return "v_pv_none_match=\"1\";";
    }
    void pause(int) override {}
};
void scan_test(Pool& pool,Second day) {
    ScanFixture f;
    auto now=day+at(8,30);
    Context ctx{pool,f,[&]{return now;}};
    Queue q(pool);
    auto run=[&] {
        {auto db=pool.acquire();
            db.exec("UPDATE jkc_ingest_job SET state='ready',due_at=to_timestamp($1),budget=12 "
                    "WHERE kind='scan' AND day='2026-12-28'",{std::to_string(now)});
        }
        auto j=q.claim("general",now);
        check(j && j->kind=="scan","Monday scan");
        auto r=run_scan(ctx,*j);
        q.finish(*j,now,r);
        return r;
    };
    f.broken_sz=f.broken_sh=f.exhausted=true;
    auto all=run();
    check(all.state=="failed" && all.counts["written"]==0 && f.probes==3,"scan three broken sources bounded");
    f.broken_sz=false; f.exhausted=false; f.malformed=true; f.probes=0;
    auto half=run();
    check(half.counts["new_listings"]==1,"official listing date");
    check(half.state=="partial" && half.counts["source_failed"]==2 && half.counts["written"]==2
          && f.probes==300,"scan retain complete board despite partial failure");
    f.broken_sh=false; f.malformed=false;
    auto full=run();
    check(full.state=="complete" && full.counts["priority"]==2 && full.counts["written"]==2,"scan independent recovery");
    auto again=run();
    check(again.state=="complete" && again.counts["written"]==0,"scan actual inserted only");
    auto db=pool.acquire();
    check(db.exec("SELECT * FROM jkc_ingest_addition").size()==4 &&
          db.exec("SELECT FROM fund_category WHERE code='581988' AND category='ETF'").size()==1,"durable scan priority");
    for (int fault=2;fault<=5;++fault) {
        f.pages=fault;
        auto broken=run();
        check(broken.state=="partial" && broken.counts.at("source_failed")==1 &&
              broken.counts.at("written")==0,"page identity, count, observation date or stock mismatch");
    }
    f.pages=1;
    auto multi=run();
    check(multi.state=="complete" && multi.counts["written"]==21 && multi.counts["new_listings"]==21,
          "honor exchange cap of twenty per page");
    f.pages=6;
    auto collision=run();
    check(collision.state=="partial" && collision.counts["listing_conflicts"]==1 &&
        db.exec("SELECT FROM jkc_ingest_listing WHERE code='169799' AND listed_on='2026-09-07'").size()==1,
        "conflicting official listing date cannot overwrite a prior witness");
    Job late;late.day="2026-12-28";
    now=day+at(8,55);
    rejects([&]{run_scan(ctx,late);},"scan cannot block 09:00");
}
void worker_test(Pool& pool,Pool& setup) {
    auto now=midnight("2026-12-30")+at(15,0,20);
    Queue q(pool);
    { auto db=setup.acquire();
        db.exec("DELETE FROM jkc_archive_authority");
        db.exec("INSERT INTO trade_calendar VALUES ('2026-12-30',true)");
    }
    auto open=midnight("2026-12-30")+at(9,10);
    q.seed(open);
    {auto db=setup.acquire();
        db.exec("DELETE FROM fund_category WHERE code='160017'");
        db.exec("INSERT INTO fund_category VALUES('160099','LOF')");
        db.exec("UPDATE fund_category SET category='ETF' WHERE code='160018'");
    }
    Quotes offline;
    Context prep{pool,offline,[&]{return open;}};
    auto roster=q.claim("roster",open);
    check(roster.has_value(),"opening roster claim");
    auto failed=run_roster(prep,*roster);
    check(failed.state=="partial" && failed.counts["absent_categories"]==2 && !offline.calls,
        "count-preserving substitution and cross-board loss");
    q.finish(*roster,open,failed);
    {auto db=setup.acquire();
        check(db.exec("SELECT FROM jkc_ingest_issue WHERE kind='roster' AND day='2026-12-30' AND resolved_at IS NULL").size()==2,
            "each omitted member is traceable");
        db.exec("INSERT INTO fund_category VALUES('160017','LOF')");
        db.exec("UPDATE fund_category SET category='LOF' WHERE code='160018'");
    }
    open+=30;
    auto retry=q.claim("roster",open);
    check(retry && retry->attempt==2,"new roster recheck");
    auto verified=run_roster(prep,*retry);
    check(verified.state=="partial" && verified.counts["absent_categories"]==1,
        "newly observed category is also witnessed");
    q.finish(*retry,open,verified);
    {auto db=setup.acquire();
        db.exec("INSERT INTO fund_category VALUES('160018','ETF')");
    }
    q.seed(now);
    { auto db=setup.acquire();
        db.exec("UPDATE jkc_ingest_job SET state='expired',lease_until=NULL WHERE NOT "
            "(kind='realtime' AND day='2026-12-30' AND slot=54000)");
    }
    Quotes source;
    source.stamp="20261230150000";
    std::atomic<bool> done{false};
    auto limit=std::chrono::steady_clock::now()+std::chrono::seconds(7);
    Context ctx{pool,source,[&]{return now;},[&]{return done || std::chrono::steady_clock::now()>=limit;}};
    std::vector<Json> receipts;
    supervise(ctx,[&](const Json& event) {receipts.push_back(event);done=true;});
    check(receipts.size()==1 && receipts.front()["state"]=="complete" &&
          receipts.front()["committed"]==true && receipts.front()["kind"]=="realtime","supervisor claims and commits");
    check(!q.claim("realtime",now+10),"restart cannot repeat committed quotation");
    {
        auto db=setup.acquire();
        db.exec("UPDATE jkc_ingest_job SET state='ready' WHERE kind='realtime' AND slot=54300 AND day='2026-12-30'");
    }
    auto first=now;
    now+=300;
    auto next=q.claim("realtime",now);
    check(next && next->slot==at(15,5),"fresh closing request");
    Context duplicate{pool,source,[&]{return now;}};
    auto repeated=run_realtime(duplicate,*next);
    q.finish(*next,now,repeated);
    auto& proof=repeated.counts.at("original").at("parts").at(0);
    check(proof.at("reused")==true && proof.at("captured_at")==iso_time(first) &&
          proof.at("observed_at")==iso_time(now) && repeated.counts.at("raw_skipped")==0,
          "identical bytes keep both the first capture and the current observation");
}
#include "profile.inc"
void database(Pool& pool,Pool& setup) {
    validate_writer(pool);
    rejects([&]{validate_writer(setup);},"never run ingestion as an owner");
    Queue q(pool);
    const auto d=midnight("2026-12-28");
    {auto db=setup.acquire();
        db.exec("INSERT INTO trade_calendar VALUES('2026-12-28',true),('2026-12-29',true)");
        db.exec("INSERT INTO jkc_archive_authority(first_day,last_day) VALUES('2026-01-01','2026-12-31')");
    }
    check(read_plan(pool,"2026-12-28")["calendar"]["trading"]==true,"plan database calendar");
    check(read_plan(pool,"2026-12-27")["calendar"]["trading"].is_null(),"unknown calendar is not a holiday");
    q.seed(d+at(8,30));
    check(q.wakeups().at("catalog")==d+at(8,10),"poll durable earliest task");
    check(!worker_status(pool,"2026-12-28").at("jobs").empty(),"read status without mutation");
    q.seed(d+at(8,31));
    auto t=d+at(13);
    check(!q.claim("realtime",t),"no request at exact transition");
    auto j=q.claim("realtime",t+20);
    check(j && j->slot==at(13) && j->attempt==1,"first claim");
    check(!q.claim("realtime",t+23),"no duplicate");
    Queue after_restart(pool);
    auto k=after_restart.claim("realtime",t+76);
    check(k && k->id==j->id && k->attempt==2,"lease reclaim");
    rejects([&]{auto db=pool.acquire(); Transaction tx(db); fence(db,*j,t+80);},"stale write");
    rejects([&]{q.finish(*j,t+81,{"complete"});},"stale receipt");
    q.finish(*k,t+82,{"partial",{{"valid",428}},true});
    check(!q.claim("realtime",t+131),"retry is delayed");
    auto third=q.claim("realtime",t+132);
    check(third && third->attempt==3,"new source attempt");
    q.finish(*third,t+135,{"complete",{{"valid",2119}}});
    check(!q.claim("realtime",t+180),"no replay after success");
    auto a=d+86400+at(8,30);
    q.seed(a);
    auto archive=q.claim("archive",a);
    check(archive && archive->day=="2026-12-28","yesterday");
    {auto db=pool.acquire();
        issue(db,*archive,"510010","name","pending_info");
    }
    q.finish(*archive,a+20,{"partial",{{"missing",51}},true});
    q.recheck(a+30);
    check(!q.claim("archive",a+31),"unverified information");
    {auto db=pool.acquire();
        db.exec("INSERT INTO fund_info(code,name,market) VALUES('510010','合成基金','SH')");
    }
    q.recheck(a+90);
    auto repeat=q.claim("archive",a+91);
    check(repeat && repeat->batch_id()!=archive->batch_id(),"late name wakes archive");
    q.finish(*repeat,a+93,{"partial",{{"missing",50}},true});
    q.recheck(a+94);
    check(!q.claim("archive",a+95),"late evidence only once");
    info_test(pool,setup,d+86400);
    realtime_test(pool,setup,d+86400);
    zero_test(pool,setup,d+86400);
    nav_test(pool,d+86400);
    scan_test(pool,d);
    estimate_test(pool,setup,d+86400);
    worker_test(pool,setup);
}
}
int main(int argc,char** argv) {
    try {
        unit();
        if (argc==3 && std::string_view(argv[1])=="--synthetic" &&
            std::string_view(argv[2]).starts_with("/tmp/ingest-pg-") &&
            std::string_view(argv[2]).find_first_not_of("/-abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==std::string_view::npos) {
            Pool pool("host="+std::string(argv[2])+" port=25434 user=test_ingest dbname=test_ingest",2);
            Pool setup("host="+std::string(argv[2])+" port=25434 user=test_fixture dbname=test_ingest",1);
            database(pool,setup);
            if (std::getenv("JKC_TEST_RECOVERY")) {
                auto base="host="+std::string(argv[2])+" port=25434 dbname=test_recovery user=";
                Pool writer(base+"test_ingest",2);
                Pool fixture(base+"test_fixture",1);
                recovery(writer,fixture,base+"test_ingest");
                auto profile="host="+std::string(argv[2])+" port=25434 dbname=test_profile user=";
                Pool market(profile+"test_market",2);
                Pool owner(profile+"test_fixture",1);
                profile_history(market,owner);
                turnover_database(market,owner);
                holiday_nav(market,owner);
            }
        } else if (argc!=1) throw std::runtime_error("invalid arguments");
        std::cout<<"PASS "<<checks<<" ingest checks\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<"FAILED after "<<checks<<" checks: "<<e.what()<<'\n';
        return 1;
    }
}
