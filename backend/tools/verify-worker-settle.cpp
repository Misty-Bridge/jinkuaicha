// Test-only adapter for deterministic cutover timestamps. This links the
// calendar-enabled worker unchanged and can only use the disposable QA socket.
#include "jkc/ingest/takeover.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main() try {
    using namespace jkc;
    using namespace jkc::ingest;
    const auto* host=std::getenv("PGHOST");
    if (!host) return 2;
    const std::string socket(host);
    constexpr std::string_view prefix="/tmp/jkc-qa-";
    if (!socket.starts_with(prefix) || socket.size()!=prefix.size()+8 ||
        socket.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_",prefix.size())!=std::string::npos)
        return 2;
    Pool pool("host="+socket+" port=25436 dbname=postgres user=qa_worker connect_timeout=3",2);
    const std::string day="2026-09-10";
    const Clock clock=[&] { return midnight(day)+at(9,11,10); };
    std::string data;
    if (!std::getline(std::cin,data) || data.size()>131072) return 2;
    const auto result=take_over(pool,day,data,clock,sha256(data));
    std::cout<<result.dump()<<'\n';
} catch (const jkc::ingest::CutoverError& e) {
    std::cerr<<e.what()<<'\n';
    return 3;
} catch (const std::exception&) {
    return 4;
}
