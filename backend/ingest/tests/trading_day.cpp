// Synthetic public quotes only. The injected clock controls the persisted queue,
// but business processing, parsing, transactions and advisory locks are real.
#include "jkc/ingest/source.hpp"
#include <atomic>
#include <chrono>
#include <iostream>

using namespace jkc;
using namespace jkc::ingest;
namespace {
using std::string;
using View=std::string_view;
const string day="2024-12-23";
const Second base=midnight(day);
void check(bool condition,const char* why) {
    if (!condition) throw std::runtime_error(why);
}
bool idle(View c) {return c.starts_with('5') && c>"511706";}
bool zero(View c) {return c.starts_with('1') && c<="160041";}
struct Synthetic final : Source {
    std::atomic<int> k_requests{0},adjusted{0},basic{0},official{0},extra{0};
    std::atomic<bool> lost{true};
    void pause(int) override {}
    string get(Feed f,View key,int) override {
        if (f==Feed::quote) {
            string raw;
            for (auto sym:split(key,',')) {
                auto c=sym.substr(2);
                std::vector<string> values(50);
                values[1]="模拟基金";
                values[2]=c;
                values[3]=values[4]="1.236";
                values[6]=zero(c)?"0":"57";
                values[37]=zero(c)?"0":"2.1201";
                values[30]=idle(c)?"20241220150000":"20241223150000";
                values[32]="0";
                raw+="v_"+string(sym)+"=\"";
                for (std::size_t i=0;i<values.size();++i) raw+=(i?"~":"")+values[i];
                raw+="\";\n";
            }
            return raw;
        }
        if (f==Feed::verify_sz) {
            ++official;
            Json s=Json::parse(R"({"code":"0","datetime":"2024-12-23 15:00","data":{"marketTime":"2024-12-23 15:00:00","name":"模拟基金","open":null,"high":null,"low":null,"close":"1.236","now":null,"amount":0,"volume":null}})");
            s["data"]["code"]=key;
            if (!zero(key)) s["data"].update(Json::parse(R"({"open":"1.230","high":"1.240","low":"1.220","now":"1.236","amount":21201,"volume":57})"));
            return s.dump();
        }
        if (f==Feed::verify_extra) {
            ++extra;
            Json rows=Json::array();
            for(auto sym:split(key,',')) {
                auto c=sym.substr(2);
                rows.push_back({{"f12",c},{"f13",0},{"f14","模拟基金"},{"f297",20241223},
                    {"f124",base+at(15,3)},{"f5",zero(c)?0:57},{"f6",zero(c)?0:21201},{"f2",zero(c)?0:1236}});
            }
            return Json{{"rc",0},{"data",{{"total",rows.size()},{"diff",rows}}}}.dump();
        }
        if (f==Feed::history || f==Feed::adjusted_history) {
            auto c=key.substr(2);
            bool adjust=f==Feed::adjusted_history;
            ++(adjust?adjusted:k_requests);
            if (!adjust && (c=="510005" || (c=="510006" && lost))) throw FeedError("timeout");
            Json rows=Json::array();
            auto bar=[&](string date,string volume) {
                rows.push_back(Json::array({date,"1.230",adjust?"1.237":"1.236","1.240","1.220",volume}));
            };
            bar(idle(c)?"2024-12-10":"2024-12-20","57.000");
            if (!idle(c) && !zero(c) && c!="510004") bar(day,"57");
            if (c=="510004" && !adjust) bar(day,"0");
            return Json{{"code",0},{"data",{{string(key),{{adjust?"qfqday":"day",rows}}}}}}.dump();
        }
        if (f==Feed::history_fallback) {
            if (key!="1.510005") throw FeedError("timeout");
            return R"({"rc":0,"data":{"code":"510005","market":1,"klines":["2024-12-23,1.230,1.236,1.240,1.220,57,21201"]}})";
        }
        if (f==Feed::nav) {
            auto date=idle(key)?"2024-12-10":key=="510002"?"2024-12-20":"2024-12-23";
            Json row{{"FSRQ",date},{"DWJZ","1.2360"},{"FCODE",key},{"SGZT","开放"},{"SHZT","开放"}};
            return Json{{"ErrCode",0},{"Data",{{"LSJZList",Json::array({row})}}}}.dump();
        }
        if (f==Feed::basic && key=="510001") {
            ++basic;
            return "<table><tr><th>基金代码</th><td>510001</td><th>基金全称</th>"
                   "<td>模拟交易型开放式指数证券投资基金</td></tr></table>";
        }
        throw FeedError("unexpected_fixture");
    }
};
void seed(Pool& pool) {
    auto db=pool.acquire();
    db.exec("INSERT INTO trade_calendar SELECT d::date,extract(isodow FROM d)<=5 "
            "FROM generate_series(date '2024-12-02',date '2024-12-27','1 day') d");
    db.exec("INSERT INTO fund_category SELECT (160000+i)::text,'LOF' FROM generate_series(1,420) i "
            "UNION ALL SELECT (510000+i)::text,'ETF' FROM generate_series(1,2221) i");
    db.exec("INSERT INTO fund_info(code,name,market) SELECT code,'模拟基金',CASE WHEN left(code,1)='5' THEN 'SH' ELSE 'SZ' END "
            "FROM fund_category WHERE code<>'510001'");
    db.exec("INSERT INTO fund_daily(code,trade_date,close,volume,amount,nav,nav_date,nav_source,data_source) "
            "SELECT code,'2024-12-20',1.236,57,21201,1.236,'2024-12-20','lsjz','tencent_kline' "
            "FROM fund_category WHERE code<='511706'");
    db.exec("INSERT INTO jkc_archive_authority(first_day,last_day) VALUES('2024-12-23','2024-12-23')");
}
void replay(Pool& pool,Pool& setup) {
    seed(setup);
    Synthetic feeds;
    std::atomic<Second> now=base+at(15,0,20);
    Context ctx{pool,feeds,[&]{return now.load();}};
    Queue q(pool);
    q.seed(now);
    auto run=[&](string lane,int time,auto fn) {
        now=base+time;
        Queue resumed(pool);
        auto task=resumed.claim(lane,now);
        if (!task) throw std::runtime_error("missing synthetic task: "+lane);
        auto start=std::chrono::steady_clock::now();
        auto outcome=fn(ctx,*task);
        if (!outcome.finalized) resumed.finish(*task,now,outcome);
        auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();
        auto summary=outcome.counts;
        summary.erase("original");
        std::cout<<task->kind<<" attempt="<<task->attempt<<" ms="<<ms<<" "<<outcome.state<<" "<<summary.dump()<<'\n';
        return outcome;
    };
    auto close=run("realtime",at(15,0,20),run_realtime);
    check(close.state=="complete" && close.counts["expected"]==2126 && close.counts["published"]==2126 &&
          close.counts["requested"]==2641 && close.counts["tradable_active"]==2085,"close denominator");
    check(close.counts["raw_retained"]==53 && close.counts["raw_skipped"]==0,"closing evidence capped");
    auto warm=run("zero",at(15,15),run_zero);
    check(warm.state=="partial" && warm.counts["verified"]==0 && feeds.official==42 && feeds.extra==3,
          "no zero without history");
    auto nav=run("nav",at(20),run_nav);
    check(nav.state=="complete" && nav.counts["accepted"]==2641,"confirmed NAV ingestion");
    auto k=run("history",at(20,30),run_history);
    check(k.state=="partial" && k.counts["failed"]==1 && k.counts["fallback"]==1 &&
          k.counts["history_only"]==556 && k.counts["zero_volume"]==1,"honest K response summary");
    feeds.lost=false;
    auto repaired=run("history",at(20,40),run_history);
    check(repaired.state=="complete" && repaired.counts["requested"]==1 && feeds.k_requests==2642,"only failed history retried");
    auto z=run("zero",at(20,45),run_zero);
    check(z.state=="complete" && z.counts["verified"]==41 && z.counts["requests"]==0,"same-day preserved originals");
    auto adjusted=run("history",at(21,15),run_history);
    check(adjusted.state=="complete" && feeds.adjusted==2641,"adjusted price vintage");
    {
        auto db=pool.acquire();
        check(db.exec("SELECT FROM fund_daily WHERE trade_date=$1 AND code='510004' AND close IS NULL",{day}).size()==1,
              "zero-volume K never promoted");
        check(db.exec("SELECT FROM fund_daily WHERE trade_date=$1 AND close=1.237",{day}).empty(),"adjusted series isolated");
        check(db.exec("SELECT FROM fund_daily WHERE trade_date=$1 AND code='160001' AND suspension_status='unknown' AND close IS NULL",{day}).size()==1,
              "pure NAV status");
        check(db.exec("SELECT FROM jkc_ingest_adjusted_check WHERE day=$1",{day}).size()==2641,"adjusted completion per code");
    }
    now=base+86400+at(8,30);
    Queue restarted(pool);
    restarted.seed(now);
    restarted.recheck(now);
    auto archive=run("archive",86400+at(8,30),run_archive);
    check(archive.state=="partial" && archive.counts["expected"]==2126 && archive.counts["pending_info"]==1 &&
          archive.counts["missing"]==1 && archive.counts["zero_saved"]==41,"pending name not forgotten");
    restarted.recheck(now+1);
    check(!restarted.claim("archive",now+2),"pre-archive evidence cannot wake a duplicate");
    check(!restarted.claim("archive",now+3600),"verified partial waits for evidence");
    auto patched=run("repair",86400+at(8,31),run_info);
    check(patched.state=="complete" && patched.counts["basic"]==1 && feeds.basic==1,"single missing identity repaired");
    restarted.recheck(now+1);
    auto final=run("archive",86400+at(8,31,2),run_archive);
    check(final.state=="complete" && final.counts["saved"]==2126 && final.counts["price_saved"]==2085 &&
          final.counts["zero_saved"]==41,"evidence-driven archive convergence");
    auto db=pool.acquire();
    check(db.exec("SELECT FROM jkc_archive_revision WHERE trade_date=$1",{day}).size()==2,"exactly two revisions");
    check(db.exec("SELECT FROM fund_daily WHERE trade_date=$1 AND volume=0 AND close IS NULL AND amount=0 "
                  "AND suspension_status='unknown' AND data_source='verified_zero'",{day}).size()==41,"verified zero shape");
    check(db.exec("SELECT FROM fund_daily WHERE trade_date=$1 AND close>0 AND premium_rate=0",{day}).size()>=2084,
          "positive at NAV is a legitimate zero premium");
    check(db.exec("SELECT FROM fund_daily WHERE trade_date=$1 AND code='510002' AND nav_date=trade_date",{day}).empty(),
          "unpublished NAV never fabricated");
}
}
int main(int argc,char** argv) {
    try {
        if (argc!=2 || !View(argv[1]).starts_with("/tmp/ingest-pg-") ||
            View(argv[1]).find_first_not_of("/-abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")!=View::npos)
            throw std::runtime_error("private synthetic database required");
        Pool pool("host="+string(argv[1])+" port=25434 user=test_ingest dbname=test_trading_day",2);
        Pool setup("host="+string(argv[1])+" port=25434 user=test_fixture dbname=test_trading_day",1);
        replay(pool,setup);
        std::cout<<"PASS synthetic trading day\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<"FAILED: "<<e.what()<<'\n';
        return 1;
    }
}
