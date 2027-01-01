#pragma once
#include <jkc/db.hpp>
#include <array>
#include <cstdint>
namespace jkc::late {
struct Body {
    std::string raw; // exact response bytes, retained separately by the trusted collector
    std::int64_t received_ms{};
    std::string collector_sha;
};
struct Bundle {
    std::string day, code, control, legacy_sha, daily_sha;
    // Official SZSE target, official control, Eastmoney mixed batch, unadjusted Tencent.
    std::array<Body,4> bodies;
};
// Trusted preimage service only. Does not accept a client-supplied identity.
Json inspect(Pool&, const std::string& day, const std::string& code);
std::string fingerprint(const Bundle&);
// expected must come from an independent trusted collector manifest.
Json ingest(Pool&, const Bundle&, const std::string& expected);
// Current supplemental view. Never an as-of lookup or an archive receipt.
Json current(Pool&, const std::string& day, const std::string& code);
// Only a lock that actually existed in time can be replayed; missing is sticky.
Json freeze(Pool&, const std::string& day, const std::string& code,
            const std::string& run_key, std::int64_t deadline_ms);
Json replay(Pool&, const std::string& day, const std::string& code,
            const std::string& run_key, std::int64_t deadline_ms);
}
