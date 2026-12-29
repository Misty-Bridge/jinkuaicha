// Exercise real scheduling, quote decoding and database publication. No public feeds.
#include <jkc/ingest/realtime.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {
using namespace jkc;
using namespace jkc::ingest;

void require(bool condition, const char* label) {
    if (!condition) throw std::runtime_error(label);
}

struct FeedTape final : Source {
    std::string fresh, old;
    int valid = 0;
    int traded_count = 0;
    int seen = 0;
    bool fail = false;

    void pause(int) override {}
    std::string get(Feed feed, std::string_view key, int timeout_ms) override {
        require(feed == Feed::quote && timeout_ms > 0, "unexpected provider");
        if (fail) throw FeedError("timeout");
        std::string result;
        for (auto item: split(key, ',')) {
            require(item.size() == 8, "bad code request");
            const int i = seen++;
            const bool positive = i < traded_count;
            std::array<std::string, 51> fields{};
            fields[0] = "1";
            fields[1] = "sample";
            fields[2] = item.substr(2);
            fields[3] = positive ? "1.02" : "1.00";
            fields[4] = "1.00";
            fields[5] = positive ? "1.00" : "0";
            fields[6] = positive ? "100" : "0";
            fields[30] = i < valid ? fresh : old;
            fields[32] = positive ? "2" : "0";
            fields[33] = positive ? "1.02" : "0";
            fields[34] = positive ? "1.00" : "0";
            fields[37] = positive ? "1.02" : "0";
            result += "v_" + std::string(item) + "=\"";
            for (size_t k=0; k<fields.size(); ++k) {
                if (k) result += '~';
                result += fields[k];
            }
            result += "\";\n";
        }
        return result;
    }
};

void run(Pool& pool, const std::string& day, int active, int noon, int close, int tail) {
    auto d = midnight(day);
    const std::string token = day.substr(0,4) + day.substr(5,2) + day.substr(8,2);
    std::string phase;
    Queue q(pool);
    FeedTape feed;
    Second now=d+at(13);
    Context ctx{pool, feed, [&]{ return now; }};
    q.seed(now);
    require(!q.claim("realtime",now), "13:00 must allow fresh source to settle");
    auto frame = [&](int seconds, const char* timestamp, const char* prior, int valid, int traded) {
        now=d+seconds;
        const auto j=q.claim("realtime",now);
        require(j.has_value(), "eligible job must be claimed");
        feed.fresh=token+timestamp;
        feed.old=token+prior;
        feed.valid=valid;
        feed.traded_count=traded;
        feed.seen=0;
        auto result=run_realtime(ctx,*j);
        require(feed.seen==active && result.counts.at("expected")==active, "membership changed");
        require(result.counts.at("valid_active")==valid, "incorrect valid count");
        require(result.counts.at("tradable_active")==std::min(valid,traded), "incorrect traded count");
        q.finish(*j, now, result);
        std::cout << day << " t=" << seconds << " valid=" << valid << " active=" << active
                  << " state=" << result.state << " traded=" << traded << '\n';
        return result;
    };
    auto bad=frame(at(13,0,20),"130017","113000",noon,active);
    require(bad.retry && bad.counts.at("published")==0, "bad noon must retry");
    require(frame(at(13,0,45),"130043","113000",active,active).state=="complete", "noon retry");
    now=d+at(15);
    require(!q.claim("realtime",now),"15:00 no premature close");
    bad=frame(at(15,0,20),"150011","145959",close,active);
    require(bad.retry && bad.counts.at("published")==0, "14:59 is not a closing quote");
    require(frame(at(15,0,45),"150040","145959",active,active).state=="complete","15:00 retry");
    auto ok=frame(at(15,5),"150459","145959",active,active);
    require(ok.state=="complete" && ok.counts.at("published")==active, "15:05 complete");
    auto digest = [&] {
        auto db=pool.acquire();
        return db.exec("SELECT md5(to_jsonb(q)::text) AS h FROM jkc_ingest_quote q "
                       "WHERE day=$1 AND phase='closing'", {day}).get(0,"h");
    };
    const auto hash=digest();
    bad=frame(at(15,10),"151000","145959",active,tail);
    require(bad.state=="retained" && bad.counts.at("retained") && bad.counts.at("published")==0,
            "cannot publish reduced closing cohort");
    require(bad.counts.at("reason")==(tail*100>=active*95?"closing_loss":"traded_coverage"),
            "quality threshold conflated with missing previously traded codes");
    require(digest()==hash, "15:10 must not replace previously good generation");
    now+=8;
    auto retry=q.claim("realtime",now);
    require(retry.has_value(), "lost final retry");
    feed.fail=true;
    auto failure=run_realtime(ctx,*retry);
    require(failure.state=="retained" && failure.counts.at("published")==0,"timeout erased close");
    q.finish(*retry,now,failure);
    require(digest()==hash, "timeout replaced original close");
}

} // namespace

int main(int argc,char** argv) {
    try {
        const char* home=std::getenv("PGHOST");
        if (!home || std::string_view(home).find("/tmp/jkc-qa-")!=0 || argc!=2) return 2;
        jkc::Pool pool("",2);
        auto day=std::string(argv[1]);
        if (day=="2024-12-23") run(pool,day,2119,428,901,2118);
        else if (day=="2024-12-24") run(pool,day,2125,646,963,2002);
        else return 2;
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<"QA failure: "<<e.what()<<'\n';
        return 1;
    }
}
