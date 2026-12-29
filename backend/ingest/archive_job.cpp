#ifdef JKC_CALENDAR_MODULE_ENABLED
#include "certified.hpp"
#endif
#include "jkc/ingest/source.hpp"
#include "jkc/archive.hpp"
#include <set>

namespace jkc::ingest {
namespace {
void require_owned_close(Connection& db,const Job& j) {
    if (!j.writer_epoch.empty() && !db.exec(R"(
        SELECT 1 FROM public.jkc_ingest_quote WHERE day=$1 AND phase='closing'
        EXCEPT
        SELECT 1 FROM public.jkc_ingest_quote p WHERE day=$1 AND phase='closing'
    )"+prior_release(true),{j.day}).empty()) throw FeedError("no_accepted_close");
}
}
Outcome run_archive(Context& ctx,const Job& j) {
    if (j.kind!="archive" || j.day>=day_of(ctx.now()) ||
        ctx.now()<midnight(j.day)+86400+at(8,30))
        throw FeedError("archive_not_due");
    const auto batch=j.batch_id();
    if (ctx.stopping()) throw FeedError("stopping");
    auto db=ctx.pool.acquire();
    Transaction tx(db);
    // The job and attempt locks, authority check, revision and daily writes
    // must share one transaction with the final queue acknowledgement.
    if (!j.writer_epoch.empty()) {
        auto fresh=ctx.pool.acquire(std::chrono::milliseconds{150});
        if (!writer_current(fresh,j.writer_epoch,j.archive_enabled))throw WriterLost();
#ifdef JKC_CALENDAR_MODULE_ENABLED
        require_day(fresh,j); // fresh snapshot outside REPEATABLE READ
#endif
        require_owned_close(fresh,j); // cheap preflight before any business writes
    }
    auto receipt=archive::submit_leased(db,j.day,j.id,j.attempt,ctx.now);
    // The independent archive CLI can validate older evidence without
    // a worker table. A registered worker must not adopt an unowned
    // residual close. Use the very same REPEATABLE READ snapshot and
    // roll back the revision and every row if ownership is missing.
    require_owned_close(db,j);
    // submit_leased establishes REPEATABLE READ as its very first statement.
    // Recheck the same snapshot before acknowledging. A gap rolls all work
    // (including any revision) back in the shared transaction.
    auto valid=db.exec(R"(
       WITH recent AS (SELECT trade_date FROM trade_calendar WHERE trade_date<$1::date AND is_trading
                       ORDER BY trade_date DESC LIMIT 5)
       SELECT FROM recent HAVING count(*)=5 AND $1::date-min(trade_date)=
          (SELECT count(*) FROM trade_calendar WHERE trade_date>=(SELECT min(trade_date) FROM recent)
             AND trade_date<$1::date)
    )",{j.day});
    if (valid.empty()) throw FeedError("calendar_gap");
    if (receipt.at("trade_date")!=j.day || receipt.at("batch_id")!=batch)
        throw FeedError("archive_receipt_mismatch");
    auto state=receipt.at("state").get<std::string>();
    auto missing=receipt.at("missing_codes").get<std::set<std::string>>();
    auto pending=receipt.at("pending_info").get<std::set<std::string>>();
    if (state=="complete" && (!missing.empty() || !receipt.at("verified").get<bool>() ||
        receipt.at("expected")!=receipt.at("saved") ||
        !meets95(receipt.at("price_saved").get<std::size_t>(),receipt.at("expected").get<std::size_t>())))
        throw FeedError("inconsistent_complete");
    auto check=db.exec(R"(
        SELECT FROM jkc_archive_revision WHERE trade_date=$1 AND batch_id=$2
            AND state=$3 AND receipt->>'fingerprint'=$4
    )",{j.day,batch,state,receipt.at("fingerprint").get<std::string>()});
    if (check.empty()) throw FeedError("archive_readback");
    if (receipt.at("verified")==true) {
        db.exec(R"(
            UPDATE jkc_ingest_issue SET resolved_at=clock_timestamp()
             WHERE kind='archive' AND day=$1 AND resolved_at IS NULL
               AND NOT (CASE WHEN source='name' THEN $2::jsonb ELSE $3::jsonb END ? code)
        )",{j.day,Json(pending).dump(),Json(missing).dump()});
    }
    for (auto& c:pending) issue(db,j,c,"name","pending_info");
    if (state=="partial") {
        for (auto& c:missing) if (!pending.contains(c)) issue(db,j,c,"price","missing_trade_evidence");
    }
    if (!pending.empty()) {
        // A short repair lane precedes the ordinary rotation. Its own code-level
        // receipt makes arrival of a late existing identity a no-op.
        db.exec(R"(
            INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
            VALUES ('repair',$1,0,to_timestamp($2::bigint),to_timestamp($3::bigint),2)
            ON CONFLICT DO NOTHING
        )",{day_of(ctx.now()),std::to_string(ctx.now()),std::to_string(midnight(day_of(ctx.now()))+86400)});
    }
    Json counts={{"batch_id",batch},{"expected",receipt.at("expected")},{"saved",receipt.at("saved")},
        {"price_saved",receipt.at("price_saved")},{"zero_saved",receipt.at("zero_codes").size()},
        {"pending_info",pending.size()},{"missing",missing.size()},{"verified",receipt.at("verified")}};
    // A verified shortfall is a durable result. Dispatch another revision
    // only after an applicable new observation, never on a blind timer.
    Outcome outcome{state,std::move(counts),false};
    if (ctx.stopping()) throw FeedError("stopping");
    fence(db,j,ctx.now());
    Queue::finish(db,j,ctx.now(),outcome);
    // This transaction deliberately uses REPEATABLE READ. Its own snapshot
    // cannot see a later legacy ACK. Use a second, fresh read from the same
    // bounded pool; if busy or no longer exclusive the revision rolls back.
    if (!j.writer_epoch.empty()) {
        auto fresh=ctx.pool.acquire(std::chrono::milliseconds{150});
        if (!writer_current(fresh,j.writer_epoch,j.archive_enabled))throw WriterLost();
#ifdef JKC_CALENDAR_MODULE_ENABLED
        require_day(fresh,j); // fresh snapshot outside REPEATABLE READ
#endif
    }
    tx.commit();
    outcome.finalized=true;
    return outcome;
}
} // namespace jkc::ingest
