#include "service.hpp"
#include <atomic>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <pthread.h>
#include <thread>
#include <sys/socket.h>

namespace {
constexpr int pending_requests=64;
class LocalServer final : public httplib::Server {
public:
    bool bind_loopback(int port) {
        if (!bind_to_port("127.0.0.1",port)) return false;
        // The packaged HTTP library can listen with a backlog of only five.
        // Set the kernel queue before accepting requests, matching the bounded
        // task queue. This changes neither worker count nor per-request limits.
        return ::listen(svr_sock_.load(),pending_requests)==0;
    }
};

std::string setting(const char* key, const char* default_value="") {
    const char* value=std::getenv(key);
    return value ? value : default_value;
}

int limit(const char* key, int fallback, int low, int high) {
    const auto value=setting(key);
    if (value.empty()) return fallback;
    int n=0;
    const auto [end,error]=std::from_chars(value.data(),value.data()+value.size(),n);
    if (error!=std::errc{} || end!=value.data()+value.size() || n<low || n>high)
        throw std::invalid_argument("invalid limit");
    return n;
}

void isolated(jkc::Pool& market, jkc::Pool& identity) {
    const auto fingerprint=[](jkc::Pool& db) {
        auto c=db.acquire();
        return c.exec("SELECT current_database() AS db,current_user AS principal");
    };
    auto a=fingerprint(market), b=fingerprint(identity);
    if (a.get(0,"db")==b.get(0,"db") || a.get(0,"principal")==b.get(0,"principal"))
        throw std::invalid_argument("different identities and databases required");
}

int run() {
    using namespace jkc;
#if JKC_IDENTITY_ONLY
    const auto role=setting("JKC_ROLE","identity");
    if (role!="identity") throw std::invalid_argument("identity-only build");
#else
    const auto role=setting("JKC_ROLE","market");
#if JKC_MARKET_ONLY
    if (role!="market") throw std::invalid_argument("market-only build");
#endif
#endif
    const int port=limit("JKC_PORT",18088,1024,65535);
    if (role!="market" && role!="identity" && role!="combined" && role!="modules")
        throw std::invalid_argument("invalid role");
    std::unique_ptr<Pool> market, identity, modules;
    if (role!="identity") {
        const auto market_dsn=setting("JKC_DATABASE_URL");
        if (market_dsn.empty()) throw std::invalid_argument("market db required");
        market=std::make_unique<Pool>(market_dsn, limit("JKC_DB_POOL",4,1,16));
    }
    if (role!="market") {
#if JKC_IDENTITY_ENABLED
        const auto identity_dsn=setting("JKC_IDENTITY_DATABASE_URL");
        if (identity_dsn.empty()) throw std::invalid_argument("identity db required");
        identity=std::make_unique<Pool>(identity_dsn,limit("JKC_IDENTITY_POOL",2,1,8));
#else
        throw std::invalid_argument("identity not linked");
#endif
    }
    if (market && identity) isolated(*market,*identity);
    if (role=="modules" || (role=="combined" && !setting("JKC_MODULES_DATABASE_URL").empty())) {
        const auto dsn=setting("JKC_MODULES_DATABASE_URL");
        if (dsn.empty()) throw std::invalid_argument("modules database required");
        modules=std::make_unique<Pool>(dsn,limit("JKC_MODULES_POOL",2,1,8));
        isolated(*market,*modules);
        isolated(*identity,*modules);
    }
    LocalServer server;
    const int workers=limit("JKC_THREADS",4,2,16);
    server.new_task_queue=[workers]{return new httplib::ThreadPool(workers,pending_requests);};
    api::setup_http(server);

    // All worker threads inherit this signal mask. Stop from normal thread
    // context, never from an asynchronous signal handler.
    std::signal(SIGPIPE,SIG_IGN);
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask,SIGINT);
    sigaddset(&mask,SIGTERM);
    sigaddset(&mask,SIGUSR1);
    if (pthread_sigmask(SIG_BLOCK,&mask,nullptr)!=0 ||
        !server.bind_loopback(port)) return 2;
    api::register_health(server,market.get(),identity.get(),modules.get());
#if !JKC_IDENTITY_ONLY
    if (market) register_api(server,*market,identity.get(),modules.get(),role!="modules");
#endif
#if JKC_IDENTITY_ENABLED
    if (identity && role!="modules") register_identity(server,*identity);
#endif
    const auto owner=pthread_self();
    bool result=false;
    std::thread listener([&]{
        result=server.listen_after_bind();
        pthread_kill(owner,SIGUSR1);
    });
    int signum=0;
    const int error=sigwait(&mask,&signum);
    api::stop_background();
    server.stop();
    listener.join();
    return error==0 && result ? 0 : 2;
}
}

int main() {
    try { return run(); }
    catch (const jkc::DbError& e) {
        std::cerr<<"database unavailable ("<<e.sqlstate()<<")\n";
    } catch (...) {
        std::cerr<<"startup failed; check role, database isolation and limits\n";
    }
    return 2;
}
