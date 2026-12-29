// The controller can change grants only in its disposable cluster. This driver
// keeps the ordinary, limited worker session open across the entire test.
#include "jkc/ingest/worker.hpp"

#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {
using namespace jkc;
using namespace jkc::ingest;

bool validate(Pool& pool, bool archive) {
    try {
        validate_writer(pool, archive);
        return true;
    } catch (const FeedError& e) {
        if (std::string_view(e.what()) != "writer_scope") throw;
        return false;
    }
}

bool probe(Pool& pool, const std::string& epoch, bool archive) {
    const auto state = probe_writer(pool, epoch, archive);
    if (state == WriterState::held) return true;
    if (state == WriterState::scope) return false;
    // A missing writer or unavailable database is not a successful denial test.
    throw std::logic_error("probe failed outside the authorization guard");
}

bool fence(Pool& pool, const std::string& epoch, bool archive) {
    auto db = pool.acquire();
    Transaction tx(db);
    try {
        writer_fence(db, epoch, archive);
        tx.commit();
        return true;
    } catch (const WriterScope&) {
        return false;
    }
}

int exercise(bool archive) {
    Pool owner("", 1);
    const std::string role = archive ? "qa_archive" : "qa_market";
    {
        auto db = owner.acquire();
        if (db.exec("SELECT current_user AS name").get(0, "name") != role) return 2;
    }
    validate_writer(owner, archive);
    const auto epoch = enter_writer(owner);
    std::cout << "ready" << std::endl;
    std::string input;
    while (std::getline(std::cin, input)) {
        if (input == "stop") return 0;
        if (input != "check") return 2;
        Pool fresh("", 1);
        const Json summary{
            {"live_validate", validate(owner, archive)},
            {"live_probe", probe(owner, epoch, archive)},
            {"live_fence", fence(owner, epoch, archive)},
            {"fresh_validate", validate(fresh, archive)},
            {"fresh_probe", probe(fresh, epoch, archive)},
            {"fresh_fence", fence(fresh, epoch, archive)}
        };
        std::cout << summary.dump() << std::endl;
    }
    return 3;
}
} // namespace

int main(int argc, char** argv) {
    const char* host = std::getenv("PGHOST");
    if (argc != 2 || !host || !std::string_view(host).starts_with("/tmp/jkc-qa-")) return 2;
    const std::string_view profile(argv[1]);
    if (profile != "market" && profile != "archive") return 2;
    try {
        return exercise(profile == "archive");
    } catch (const jkc::DbError& e) {
        std::cerr << "PostgreSQL " << e.sqlstate() << '\n';
    } catch (const std::exception&) {
        std::cerr << "worker scope check could not complete\n";
    }
    return 1;
}
