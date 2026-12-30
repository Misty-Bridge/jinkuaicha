#include "market.hpp"
#include <atomic>
#include <chrono>
#include <ctime>
#include <thread>

namespace jkc::api {
namespace {
std::string utc_now() {
    const auto now=std::time(nullptr);
    std::tm t{};
    gmtime_r(&now,&t);
    char buf[32]={};
    std::strftime(buf,sizeof(buf),"%Y-%m-%dT%H:%M:%SZ",&t);
    return buf;
}

struct Stream {
    std::shared_ptr<std::atomic<int>> active;
    std::map<std::string,Json> previous;
    explicit Stream(std::shared_ptr<std::atomic<int>> counter) : active(std::move(counter)) {}
    ~Stream() { --*active; }
    std::string frame(const PublicMarket& market) {
        std::string encoded;
        std::map<std::string,Json> next;
        market->respond([&](const std::shared_ptr<const Board>& board) {
            next.clear();
            encoded=render(*board,next);
        });
        // A render may be discarded after a receipt or clock change.
        previous=std::move(next);
        return encoded;
    }
    std::string render(const Board& board,std::map<std::string,Json>& next) const {
        Json changes=Json::array();
        for (const auto& [code,item]:board.funds) {
            const auto& row=item.data;
            const auto& time=field(row,"price_time");
            if (!positive(field(row,"realtime_price")) || !time.is_string() ||
                field(row,"price_date")!=field(board.meta,"latest_trading_date")) continue;
            auto found=previous.find(code);
            if (found!=previous.end() && time<found->second.at("price_time")) continue;
            Json current=Json::object();
            for (auto k:{"realtime_price","change_pct","volume","turnover_rate","batch_id",
                         "suspension_status","is_suspended","price_date","price_time","amount"})
                current[k]=field(row,k);
            next.emplace(code,current);
            if (found!=previous.end() && current==found->second) continue;
            changes.push_back({{"code",code},{"fields",std::move(current)}});
        }
        Json event={{"type",changes.empty()?"heartbeat":"realtime"},{"ts",utc_now()},
                    {"latest_trading_date",board.meta.at("latest_trading_date")},
                    {"source_time",board.meta.at("source_time")}};
        if (!changes.empty()) event["changes"]=std::move(changes);
        auto body="retry: 15000\ndata: "+event.dump()+"\n\n";
        return body;
    }
};
}

void register_stream(Server& server,const PublicMarket& market) {
    auto active=std::make_shared<std::atomic<int>>(0);
    server.Get("/api/v1/stream",[market,active](const Request& req,Response& res) {
        // Synchronous connections consume a worker. Reserve capacity for
        // short requests and arrange bounded reconnects through EventSource.
        if (active->fetch_add(1)>=1) {
            --*active;
            res.set_header("Retry-After","15");
            throw Error(503,"行情流已满，请稍后重试");
        }
        auto stream=std::make_shared<Stream>(active);
        // Check availability before sending headers, but select the generation
        // when the sink is ready. No buffered first frame can cross the bell.
        (void)market->snapshot();
        res.set_header("X-Accel-Buffering","no");
        res.set_chunked_content_provider("text/event-stream; charset=utf-8",
            [market,stream,closed=req.is_connection_closed,frames=0]
            (std::size_t,httplib::DataSink& sink) mutable {
                if (frames>=20 || stopping()) { sink.done(); return true; }
                for (int i=0;frames && i<120;++i) {
                    if (stopping() || closed() || !sink.is_writable()) {
                        sink.done();
                        return true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                }
                try {
                    auto event=stream->frame(market);
                    ++frames;
                    return sink.write(event.data(),event.size());
                } catch (...) {
                    const std::string event="data: {\"type\":\"error\",\"message\":\"行情暂不可用\"}\n\n";
                    sink.write(event.data(),event.size());
                    sink.done();
                    return true;
                }
            });
    });
}
} // namespace jkc::api
