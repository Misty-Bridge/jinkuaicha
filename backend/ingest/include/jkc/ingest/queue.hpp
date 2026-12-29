#pragma once
#include "jkc/db.hpp"
#include "jkc/ingest/legacy.hpp"
#include "jkc/ingest/plan.hpp"
#include <functional>
#include <map>

namespace jkc::ingest {
using Clock = std::function<Second()>;

struct Outcome {
    std::string state;
    Json counts = Json::object();
    bool retry = false;
    bool finalized = false; // business and queue acknowledgement committed together
};

class WriterLost : public std::runtime_error {
public:
    WriterLost():std::runtime_error("writer_lost") {}
};
class WriterScope : public std::runtime_error {
public:
    WriterScope():std::runtime_error("writer_scope") {}
};
// Internal SQL suffix for quote / estimate rows aliased p. The reader
// grants are separate; this only protects worker-side carry-forward.
std::string prior_release(bool quote);
bool archive_access(Connection&,bool archives);
bool writer_current(Connection&,const std::string& epoch,bool archives);
void writer_fence(Connection&,const std::string& epoch,bool archives);
class Queue {
    Pool& pool_;
    const std::string writer_;
    const bool archives_;
public:
    explicit Queue(Pool& pool,const std::string& writer={},bool archives=true)
        :pool_(pool),writer_(writer),archives_(archives) {}
    void adopt(Second now);
    bool seed(Second now);
    std::map<std::string,Second> wakeups();
    std::optional<Job> claim(std::string_view lane, Second now);
    void finish(const Job&, Second now, const Outcome&);
    static void finish(Connection&, const Job&, Second now, const Outcome&);
    void recheck(Second now);
};

// All feed mutations call this within the write transaction. A timed-out worker
// must not complete or overwrite the next owner's attempt.
bool seed_jobs(Connection&,Second now,bool archives);
void limit_waits(Connection&,int statement_ms,int lock_ms);
void fence(Connection&, const Job&, Second now);
void signal(Connection&, std::string_view day, std::string_view code, std::string_view reason);
void issue(Connection&, const Job&, std::string_view code, std::string_view source, std::string_view reason);
void resolved(Connection&, const Job&, std::string_view code, std::string_view source);
} // namespace jkc::ingest
