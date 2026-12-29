#include "jkc/ingest/history.hpp"
#include "jkc/ingest/worker.hpp"
#include "jkc/ingest/takeover.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>

namespace {
using namespace jkc;
using namespace jkc::ingest;
using View=std::string_view;
std::atomic<bool> stopping{false};
static_assert(std::atomic<bool>::is_always_lock_free);
extern "C" void stop_worker(int) {stopping.store(true,std::memory_order_relaxed);}
Second clock_seconds() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
std::string source_packet(std::size_t limit=4*1024*1024) {
    std::string bytes;
    std::array<char,8192> part{};
    while (std::cin) {
        std::cin.read(part.data(),part.size());
        auto size=static_cast<std::size_t>(std::cin.gcount());
        if (bytes.size()+size>limit) throw FeedError("packet_limit");
        bytes.append(part.data(),size);
    }
    if (bytes.empty() || !std::cin.eof()) throw FeedError("packet_error");
    return bytes;
}
void output(const Json& event) { std::cout<<event.dump()<<'\n'<<std::flush; }
int run(int argc,char** argv) {
    if (argc==1 || (argc==2 && View(argv[1])=="--help")) {
        std::cout<<"jkc_worker --preflight DAY | --plan DAY | --status DAY | --inspect-info DAY [CODE ...]\n"
                   "           --check-evidence DAY [--apply --expect SHA256] < packet.json\n"
                   "           --takeover-plan DAY | --takeover DAY [--apply --expect SHA256] < packet.json\n"
                   "           --run  (continuous writer; requires explicit handover)\n";
        return 0;
    }
#ifdef JKC_HISTORIC_CLI
    // This executable is solely for the read-only, synthetic pre-calendar fixtures.
    if (View(argv[1])=="--run" || View(argv[1])=="--takeover") throw FeedError("fixture_read_only");
    for (int i=2;i<argc;++i) if (View(argv[i])=="--apply") throw FeedError("fixture_read_only");
#endif
    const char* dsn=std::getenv("JKC_DATABASE_URL");
    const char* host=std::getenv("PGHOST");
    if ((!dsn || !*dsn) && (!host || !*host)) throw FeedError("database_required");
    Pool pool(dsn?dsn:"",2);
    const View cmd=argv[1];
    const auto flag=std::getenv("JKC_INGEST_ARCHIVE_ENABLED");
    const bool archives=flag && View(flag)=="1";
    if (cmd=="--run" && argc==2) {
        auto enabled=std::getenv("JKC_INGEST_ENABLED");
        if (!enabled || View(enabled)!="1") throw FeedError("not_enabled");
        std::signal(SIGINT,stop_worker);
        std::signal(SIGTERM,stop_worker);
        std::signal(SIGPIPE,SIG_IGN);
        auto startup=inspect_startup(pool,day_of(clock_seconds()),archives);
        output(startup);
        if (startup.at("mode")=="writer_running") return 0;
        if (startup.at("mode")=="cutover_legacy_resumed") throw LegacyActive();
        if (startup.at("can_start")!=true) throw FeedError("not_ready");
        std::string claim;
        try {claim=enter_writer(pool);}
        catch (const FeedError& e) {
            if (View(e.what())!="writer_running") throw;
            output({{"event","ingest_v1"},{"state","standby"}});
            return 0;
        }
        const char* pin=std::getenv("JKC_INGEST_TAKEOVER_SHA256");
        require_cutover(pool,claim,pin?pin:"",clock_seconds(),archives);
        PublicSource source;
        Context ctx{pool,source,clock_seconds,[]{return stopping.load(std::memory_order_relaxed);}};
        supervise(ctx,output,claim,archives);
        return 0;
    }
    if (argc<3 || !iso_day(argv[2])) throw FeedError("invalid_cli");
    const std::string day=argv[2];
    if (cmd=="--takeover-plan" && argc==3) output(cutover_plan(pool,day));
    else if (cmd=="--takeover" && (argc==3 || argc==6)) {
        std::optional<std::string> expected;
        if (argc==6) {
            auto enabled=std::getenv("JKC_INGEST_ENABLED");
            if (View(argv[3])!="--apply" || View(argv[4])!="--expect" || !enabled ||
                View(enabled)!="1" || archives) throw CutoverError("cutover_disabled");
            auto ready=inspect_startup(pool,day,false);
            if (ready.at("mode")=="cutover_legacy_resumed") throw LegacyActive();
            if (ready.at("can_start")!=true) throw CutoverError("cutover_preflight");
            expected=argv[5];
        }
        output(take_over(pool,day,source_packet(131072),clock_seconds,expected));
    }
    else if (cmd=="--preflight" && argc==3) output(inspect_startup(pool,day,archives));
    else if (cmd=="--plan" && argc==3) output(read_plan(pool,day));
    else if (cmd=="--status" && argc==3) output(worker_status(pool,day));
    else if (cmd=="--inspect-info" && argc<=503) {
        std::vector<std::string> codes(argv+3,argv+argc);
        output(inspect_info(pool,day,codes));
    } else if (cmd=="--check-evidence" && (argc==3 || argc==6)) {
        std::optional<std::string> digest;
        if (argc==6) {
            if (View(argv[3])!="--apply" || View(argv[4])!="--expect" ||
                View(argv[5]).size()!=64 || View(argv[5]).find_first_not_of("0123456789abcdef")!=View::npos)
                throw FeedError("invalid_cli");
            if (!archives) throw FeedError("archive_not_enabled");
            validate_writer(pool);
            digest=argv[5];
        }
        output(verify_import(pool,day,source_packet(),digest));
    } else throw FeedError("invalid_cli");
    return 0;
}
}
int main(int argc,char** argv) {
    try { return run(argc,argv); }
    catch(const jkc::ingest::LegacyActive&) {
        std::cerr<<jkc::Json{{"state","error"},{"stage","cutover_legacy_resumed"}}.dump()<<'\n';
    } catch(const jkc::ingest::CutoverError& e) {
        // CutoverError only carries fixed stage identifiers, never input bytes.
        std::cerr<<jkc::Json{{"state","error"},{"stage",e.what()}}.dump()<<'\n';
    } catch(const jkc::DbError& e) {
        auto state=e.sqlstate();
        if (state.size()!=5 || state.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ")!=View::npos)
            state="unknown";
        std::cerr<<"{\"state\":\"error\",\"stage\":\"database\",\"sqlstate\":\""<<state<<"\"}\n";
    } catch(const std::exception&) {
        std::cerr<<"{\"state\":\"error\",\"stage\":\"invalid_or_disabled\"}\n";
    }
    return 2;
}
