#pragma once
#include "jkc/ingest/worker.hpp"
namespace jkc::ingest {
class CutoverError : public std::runtime_error {
public:
    explicit CutoverError(const char* reason):std::runtime_error(reason){}
};
Json cutover_plan(Pool&,const std::string& day);
// An empty expected hash means inspection only. The caller never supplies time
// via the CLI. Tests inject a clock to cover rollover and expiry atomically.
Json take_over(Pool&,const std::string& day,std::string_view bytes,const Clock& now,
               const std::optional<std::string>& expected={});
void require_cutover(Pool&,const std::string& epoch,std::string_view expected,
                     Second now,bool archives);
} // namespace jkc::ingest
