#ifdef JKC_CALENDAR_MODULE_ENABLED
#include "certified.hpp"
#endif
#include "jkc/ingest/queue.hpp"
#include "jkc/ingest/trade.hpp"
#include "jkc/ingest/basic.hpp"
#include <algorithm>
#include <set>
#include <stdexcept>

namespace jkc::ingest {
namespace {
using std::to_string;
constexpr int lease(std::string_view kind) {
    if (kind=="realtime") return 55;
    if (kind=="archive" || kind=="estimate" || kind=="save_estimate") return 300;
    return 180;
}
void expire(Connection& db, Second now,bool archives) {
    db.exec(R"(
        WITH expired AS (
          UPDATE jkc_ingest_job SET
            state=CASE WHEN kind='archive' THEN 'manual' ELSE 'expired' END,
            result=result || '{"reason":"deadline_or_budget"}', lease_until=NULL,
            updated_at=to_timestamp($1::bigint)
          WHERE ($2::boolean OR kind NOT IN ('archive','repair'))
            AND day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
            AND state IN ('running','ready','retry') AND
            (deadline<=to_timestamp($1::bigint) OR
             (attempt>=budget AND (state<>'running' OR lease_until<=to_timestamp($1::bigint))))
          RETURNING id,attempt
        )
        UPDATE jkc_ingest_attempt a SET state='expired',finished_at=to_timestamp($1::bigint)
        FROM expired e WHERE e.id=a.job_id AND a.attempt=e.attempt AND a.state='running'
    )",{to_string(now),archives?"true":"false"});
}
}

namespace {
// The market-only role must not have even one INSERT column on revisions.
// Conversely, a separate archive-enabled worker needs the full table grant.
// Use the very same predicate on startup, after reconnection and at commit.
// Inspect effective permissions, including inherited and PUBLIC grants.
const std::string archive_permissions=R"(
    (CASE WHEN $1::boolean THEN has_table_privilege('public.jkc_archive_revision','INSERT')
          ELSE NOT has_any_column_privilege('public.jkc_archive_revision','INSERT') END)
    AND has_table_privilege('public.jkc_ingest_cutover','SELECT')
    AND NOT has_any_column_privilege('public.jkc_ingest_cutover','UPDATE')
    AND NOT has_table_privilege('public.jkc_ingest_cutover','DELETE,TRUNCATE,TRIGGER')
    AND NOT has_any_column_privilege('public.jkc_archive_revision','UPDATE')
    AND NOT has_table_privilege('public.jkc_archive_revision','DELETE,TRUNCATE,TRIGGER')
    AND NOT EXISTS (
        SELECT FROM unnest(ARRAY['public.jkc_archive_authority'::regclass,
                    'public.jkc_archive_excerpt_release'::regclass,'public.archive_daily'::regclass,
                    to_regclass('public.archive_activation')]) AS protected(rel)
        WHERE rel IS NOT NULL AND (has_any_column_privilege(rel,'INSERT,UPDATE')
           OR has_table_privilege(rel,'DELETE,TRUNCATE,TRIGGER')))
)";
}
bool archive_access(Connection& db,bool archives) {
    static const auto sql="SELECT "+archive_permissions+" AS allowed";
    return db.exec(sql,{archives?"true":"false"}).get(0,"allowed")=="t";
}

bool writer_current(Connection& db,const std::string& epoch,bool archives) {
    if (epoch.empty()) return false;
    // Same pg_locks snapshot and connection. A replaced pooled backend does
    // not inherit the previous session's claim or its authorization check.
    static const auto query=R"(
        WITH held AS MATERIALIZED (
          SELECT pid,classid,objid FROM pg_catalog.pg_locks
           WHERE locktype='advisory' AND granted AND objsubid=2 AND mode='ExclusiveLock'
             AND database=(SELECT oid FROM pg_catalog.pg_database WHERE datname=current_database())
             AND classid IN (1246446381,1246446382)
        )
        SELECT EXISTS(SELECT FROM held a JOIN held b USING(pid)
         WHERE a.classid=1246446381 AND a.objid=3 AND b.classid=1246446382
           AND b.objid=($2::bigint%2147483647)::oid) AS owns, )"+archive_permissions+
           " AS allowed, EXISTS(SELECT FROM public.jkc_ingest_cutover c WHERE "+legacy_predicate()+") AS resumed";
    auto row=db.exec(query,{archives?"true":"false",epoch});
    if (row.get(0,"resumed")!="f") throw LegacyActive();
    if (row.get(0,"owns")!="t") return false;
    if (row.get(0,"allowed")!="t") throw WriterScope();
    return true;
}

void writer_fence(Connection& db,const std::string& epoch,bool archives) {
    if (epoch.empty()) return;
    if (!db.in_transaction()) throw std::logic_error("writer_transaction");
    db.exec("SELECT pg_advisory_xact_lock_shared(1246446381,4)");
    if (!writer_current(db,epoch,archives)) throw WriterLost();
}

void Queue::adopt(Second now) {
    if (writer_.empty()) return;
    auto db=pool_.acquire(std::chrono::milliseconds(150));
    Transaction tx(db);
    // A takeover must wait for the previous writer's last fenced transaction,
    // never for a network request or the full lease. Do not inherit unguarded
    // manual attempts. Recovery stays within the maximum attempt budget.
    if (db.exec("SELECT pg_try_advisory_xact_lock(1246446381,4) ok").get(0,"ok")!="t")
        throw DbError("55P03");
    if (!writer_current(db,writer_,archives_)) throw WriterLost();
    limit_waits(db,1500,150);
    db.exec(R"(
        UPDATE jkc_ingest_job j SET lease_until=least(lease_until,to_timestamp($2::bigint)),
              budget=least(12,greatest(budget,j.attempt+1)),updated_at=to_timestamp($2::bigint)
          FROM jkc_ingest_attempt a
         WHERE j.state='running' AND a.state='running' AND j.id=a.job_id AND a.attempt=j.attempt
           AND a.result->>'writer_epoch' IS NOT NULL AND a.result->>'writer_epoch'<>$1
           AND j.deadline>to_timestamp($2::bigint) AND j.attempt<12
           AND ($3::boolean OR j.kind NOT IN ('archive','repair'))
          AND j.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
           AND (j.kind<>'archive' OR EXISTS(SELECT FROM jkc_archive_authority p
                    WHERE j.day BETWEEN p.first_day AND p.last_day))
    )",{writer_,to_string(now),archives_?"true":"false"});
    if (!writer_current(db,writer_,archives_)) throw WriterLost();
    tx.commit();
}

bool Queue::seed(Second now) {
    auto db = pool_.acquire();
    Transaction tx(db);
    writer_fence(db,writer_,archives_);
    auto ready=seed_jobs(db,now,archives_);
    writer_fence(db,writer_,archives_);
    tx.commit();
    return ready;
}

bool seed_jobs(Connection& db,Second now,bool archives) {
    if (!db.in_transaction()) throw std::logic_error("seed_transaction");
    auto day = day_of(now);
#ifdef JKC_CALENDAR_MODULE_ENABLED
    auto proof=attest(db,day);
    bool ready=proof.ok();
    auto tasks=plan_day(day,ready?proof.trading:std::nullopt);
#else
    bool ready=true;
    auto trading = db.exec("SELECT is_trading FROM trade_calendar WHERE trade_date=$1::date",{day});
    auto tasks = plan_day(day, trading.empty() ? std::nullopt :
                          std::optional<bool>(trading.get(0,"is_trading")=="t"));
#endif
    Json rows = Json::array();
    for (auto& j : tasks) {
        if (!ready && j.kind!="maintenance")continue;
        if (j.deadline <= now || (!archives && j.kind=="archive")) continue;
        rows.push_back({{"kind",j.kind},{"day",day},{"slot",j.slot},{"due",j.due},
                        {"expiry",j.deadline},{"budget",j.budget}});
    }
    db.exec(R"(
        INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
        SELECT kind,day,slot,to_timestamp(due),to_timestamp(expiry),budget
        FROM jsonb_to_recordset($1::jsonb) AS x(kind text, day date, slot int, due bigint, expiry bigint, budget int)
        WHERE (kind<>'archive' OR EXISTS(SELECT FROM jkc_archive_authority a
                  WHERE x.day BETWEEN a.first_day AND a.last_day))
          AND x.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
          AND NOT EXISTS (SELECT FROM jkc_ingest_job prior
                    WHERE prior.day=x.day AND prior.kind=x.kind AND prior.slot=x.slot)
        ON CONFLICT(kind,day,slot) DO NOTHING
    )",{rows.dump()});
    // Reconstruct a missed dispatch only for witnessed market days in the
    // explicit authority interval. Do not fan out over a fresh database.
    auto through=day;
    bool prior_allowed=ready;
#ifdef JKC_CALENDAR_MODULE_ENABLED
    // A disputed new year must not suppress an already witnessed close of
    // the previous (independently verified) year on the next calendar day.
    if (archives && !ready && day_of(now-7*86400).substr(0,4)!=day.substr(0,4)) {
        through=day.substr(0,4)+"-01-01";
        prior_allowed=attest(db,day_of(midnight(through)-86400)).ok();
    }
#endif
    if (archives && prior_allowed) db.exec(R"(
        INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
        SELECT 'archive',d,30600,
              (d+1+TIME '08:30') AT TIME ZONE 'Asia/Shanghai',
              (d+8+TIME '00:00') AT TIME ZONE 'Asia/Shanghai',4
        FROM (SELECT DISTINCT day AS d FROM jkc_ingest_roster
              WHERE day >= $1::date-7 AND day<$2::date) w
        JOIN trade_calendar c ON c.trade_date=w.d AND c.is_trading
        WHERE EXISTS(SELECT FROM jkc_archive_authority a WHERE w.d BETWEEN a.first_day AND a.last_day)
          AND w.d>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
          AND NOT EXISTS(SELECT FROM jkc_archive_revision v WHERE v.trade_date=w.d)
          AND NOT EXISTS(SELECT FROM archive_daily l WHERE l.trade_date=w.d)
          AND NOT EXISTS(SELECT FROM jkc_ingest_job j WHERE j.kind='archive' AND j.day=w.d AND slot=30600)
        ON CONFLICT(kind,day,slot) DO NOTHING
    )",{day,through});
    expire(db,now,archives);
    return ready;
}

namespace {
std::string lane_of(const std::string& name) {
    if (name=="estimate" || name=="save_estimate") return "estimate";
    if (name=="history" || name=="adjusted") return "history";
    if (name=="scan" || name=="maintenance" || name=="holdings" || name=="info") return "catalog";
    return name;
}
}
std::map<std::string,Second> Queue::wakeups() {
    auto db=pool_.acquire();
    auto jobs=db.exec(R"(
        SELECT kind, floor(extract(epoch FROM min(CASE WHEN state='running' THEN lease_until ELSE due_at END))) AS wake
        FROM jkc_ingest_job
        WHERE state IN ('running','ready','retry') AND attempt<budget
          AND day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
          AND (kind<>'archive' OR EXISTS(SELECT FROM jkc_archive_authority a
              WHERE day BETWEEN a.first_day AND a.last_day))
        GROUP BY kind
    )");
    std::map<std::string,Second> out;
    for (std::size_t i=0;i<jobs.size();++i) {
        auto lane=lane_of(jobs.get(i,"kind"));
        if (!archives_ && (lane=="archive" || lane=="repair")) continue;
        const Second when=std::stoll(jobs.get(i,"wake"));
        if (!out.contains(lane) || out[lane]>when) out[lane]=when;
    }
    return out;
}


static const std::string& pending_sql();

std::optional<Job> Queue::claim(std::string_view lane, Second now) {
    if (lane!="realtime" && lane!="estimate" && lane!="general" && lane!="archive" && lane!="nav" &&
        lane!="history" && lane!="roster" && lane!="zero" && lane!="catalog" && lane!="repair")
        throw std::invalid_argument("invalid_worker_lane");
    if (!archives_ && (lane=="archive" || lane=="repair" || lane=="general")) return {};
    auto db = pool_.acquire(writer_.empty()?std::chrono::milliseconds(5000):std::chrono::milliseconds(150));
    Transaction tx(db);
    writer_fence(db,writer_,archives_);
    // Serialize the short claim only. Never retain this lock across a fetch.
    if (db.exec("SELECT pg_try_advisory_xact_lock(1246446381,2) AS held").get(0,"held")!="t") return {};
    // A standalone lease verifier may use the original daily archive
    // schema. A production writer always requires the installed handoff.
    const bool switched=!writer_.empty() || db.exec(
        "SELECT to_regclass('public.jkc_ingest_cutover') IS NOT NULL AS present").get(0,"present")=="t";
    const std::string ownership=switched?R"(
          AND NOT EXISTS(SELECT FROM public.jkc_ingest_cutover c WHERE j.day<c.cutover_day
                OR (c.cutover_day=j.day AND c.slots @> jsonb_build_array(jsonb_build_object(
                  'kind',j.kind,'slot',j.slot,'state','complete'))))
    )":"";
    auto rows = db.exec(R"(
        SELECT id,kind,day,slot,extract(epoch FROM due_at)::bigint due,
               extract(epoch FROM deadline)::bigint expiry,attempt,budget
        FROM jkc_ingest_job j
        WHERE (($1='general' AND kind NOT IN ('estimate','save_estimate','archive','realtime')) OR
                 (CASE WHEN kind IN ('estimate','save_estimate') THEN 'estimate'
                       WHEN kind IN ('history','adjusted') THEN 'history'
                       WHEN kind IN ('scan','maintenance','holdings','info') THEN 'catalog'
                       ELSE kind END)=$1)
          AND due_at<=to_timestamp($2::bigint) AND deadline>to_timestamp($2::bigint)
    )"+ownership+R"(
          AND (j.kind<>'archive' OR EXISTS (SELECT FROM jkc_archive_authority a
                  WHERE j.day BETWEEN a.first_day AND a.last_day))
          AND attempt<budget AND (state IN ('ready','retry') OR
                (state='running' AND lease_until<=to_timestamp($2::bigint)))
          AND NOT EXISTS(SELECT FROM jkc_ingest_job b WHERE b.state='running'
                AND (b.kind=j.kind OR (b.kind IN ('estimate','save_estimate') AND j.kind IN ('estimate','save_estimate')))
                AND b.id<>j.id AND b.lease_until>to_timestamp($2::bigint))
        ORDER BY CASE WHEN kind='realtime' THEN 0 WHEN kind='scan' THEN 1
                      WHEN kind='save_estimate' THEN 2 ELSE 3 END, due_at,id
        LIMIT 1 FOR UPDATE SKIP LOCKED
    )",{std::string(lane),to_string(now)});
    if (rows.empty()) { tx.commit(); return {}; }
    Job j;
    j.writer_epoch=writer_;
    j.archive_enabled=archives_;
    auto id = rows.get(0,"id");
    j.id=std::stoll(id);
    j.kind=rows.get(0,"kind");
    j.day=rows.get(0,"day");
    j.slot=std::stoi(rows.get(0,"slot"));
    j.due=std::stoll(rows.get(0,"due"));
    j.deadline=std::stoll(rows.get(0,"expiry"));
    j.attempt=std::stoi(rows.get(0,"attempt"))+1;
    j.budget=std::stoi(rows.get(0,"budget"));
#ifdef JKC_CALENDAR_MODULE_ENABLED
    // Fail before incrementing the attempt counter, including a stale seed.
    if (!permitted(db,j)) {tx.commit();return {};}
#endif
    db.exec(R"(
        UPDATE jkc_ingest_attempt SET state='abandoned',finished_at=to_timestamp($2::bigint)
        WHERE job_id=$1 AND state='running'
    )",{id,to_string(now)});
    // Bind a publication attempt at claim time. Never infer its generation
    // later from whichever process happens to own the lock during a read.
    const std::string receipt=(!writer_.empty() &&
        (j.kind=="realtime" || j.kind=="estimate" || j.kind=="save_estimate"))
        ? R"( || coalesce((SELECT jsonb_build_object('cutover_sha256',packet_sha256)
                              FROM public.jkc_ingest_cutover),'{}'::jsonb))" : "";
    db.exec(R"(
        WITH claimed AS (
            UPDATE jkc_ingest_job SET attempt=attempt+1,state='running',
              lease_until=to_timestamp($2::bigint),updated_at=to_timestamp($3::bigint)
            WHERE id=$1 RETURNING id,attempt,updated_at
        )
        INSERT INTO jkc_ingest_attempt(job_id,attempt,started_at,result)
        SELECT id,attempt,updated_at,CASE WHEN $4::text='' THEN '{}'::jsonb
             ELSE jsonb_build_object('writer_epoch',$4::text) )"+receipt+R"( END FROM claimed
    )",{id,to_string(std::min(j.deadline,now+lease(j.kind))),to_string(now),writer_});
    if (j.kind=="archive") {
        // Minimal archive roles may only read the queue and set claimed_at.
        // Do not parse the market evidence query for non-price signals.
        auto pending=db.exec(R"(
            SELECT bool_or(reason='daily') AS daily FROM jkc_ingest_recheck
             WHERE day=$1 AND claimed_at IS NULL AND reason IN ('daily','name','verified_zero')
             HAVING count(*)>0
        )",{j.day});
        if (!pending.empty() && pending.get(0,"daily")=="t") {
            if (!switched) throw std::runtime_error("archive_daily_dependencies");
            db.exec(pending_sql()+R"(
                UPDATE jkc_ingest_recheck r SET claimed_at=to_timestamp($2::bigint)
                  FROM eligible e WHERE r.day=$3::date
                    AND (r.day,r.code,r.reason,r.detected_at)=(e.day,e.code,e.reason,e.detected_at)
                    AND r.claimed_at IS NULL AND r.reason IN ('daily','name','verified_zero')
            )",{day_of(now),to_string(now),j.day});
        } else if (!pending.empty()) {
            // A concurrent daily notification must wait for full validation.
            db.exec(R"(
                UPDATE jkc_ingest_recheck SET claimed_at=to_timestamp($2::bigint)
                 WHERE day=$1 AND claimed_at IS NULL AND reason IN ('name','verified_zero')
            )",{j.day,to_string(now)});
        }
    }
    writer_fence(db,writer_,archives_);
#ifdef JKC_CALENDAR_MODULE_ENABLED
    if (!permitted(db,j)) return {}; // rollback a mid-claim change
#endif
    tx.commit();
    return j;
}

void limit_waits(Connection& db,int statement_ms,int lock_ms) {
    if (!db.in_transaction() || statement_ms<=0 || lock_ms<=0) throw std::logic_error("invalid_limits");
    auto result=db.exec(R"(
      SELECT CASE WHEN s.setting::int=0 OR s.setting::int>cap.ms
        THEN pg_catalog.set_config(s.name,cap.ms::text,true) ELSE s.setting END
      FROM pg_catalog.pg_settings s
      JOIN (VALUES ('statement_timeout',$1::int),('lock_timeout',$2::int)) cap(name,ms)
        ON s.name=cap.name AND s.unit='ms'
    )",{to_string(statement_ms),to_string(lock_ms)});
    if (result.size()!=2) throw DbError("08001");
}

void fence(Connection& db, const Job& j, Second now) {
    // Keep lock order (shared writer lock before job row), but test
    // ownership *after* any wait on the job. A legacy ACK can arrive
    // during that wait; READ COMMITTED gives the final statement fresh data.
    if (!j.writer_epoch.empty()) {
        if (!db.in_transaction()) throw std::logic_error("writer_transaction");
        db.exec("SELECT pg_advisory_xact_lock_shared(1246446381,4)");
    }
    auto current = db.exec(R"(
        UPDATE jkc_ingest_job SET lease_until=LEAST(deadline,to_timestamp($4::bigint))
        WHERE id=$1 AND attempt=$2 AND state='running' AND lease_until>to_timestamp($3::bigint)
          AND deadline>to_timestamp($3::bigint) RETURNING id
    )",{to_string(j.id),to_string(j.attempt),to_string(now),to_string(now+lease(j.kind))});
    if (current.empty()) throw std::runtime_error("lease_lost");
#ifdef JKC_CALENDAR_MODULE_ENABLED
    require_day(db,j);
#endif
    if (!j.writer_epoch.empty() && !writer_current(db,j.writer_epoch,j.archive_enabled)) throw WriterLost();
}

std::string prior_release(bool quote) {
    // Before the first owned generation, an older deployment's residual
    // slice is neither a denominator nor a valid same-slot result.
    const std::string release=quote?R"(
        AND j.kind='realtime' AND j.state IN ('complete','partial')
        AND p.published_at>=c.imported_at AND p.generated_at<=p.published_at
        AND p.published_at<a.finished_at+interval '1 second'
        AND p.phase=CASE WHEN j.slot<54000 THEN 'intraday' ELSE 'closing' END
        AND (j.result - 'published' - 'writer_epoch' - 'cutover_sha256')=p.meta
    )":R"(
        AND j.kind IN ('estimate','save_estimate') AND j.slot=p.slot
        AND j.state IN ('complete','confirmed')
        AND NOT (j.result ? 'reused') AND j.result->'count'=p.meta->'count'
        AND (j.state='confirmed')=(p.meta->'all_confirmed'='true'::jsonb)
    )";
    return R"(
      AND (NOT EXISTS(SELECT FROM public.jkc_ingest_cutover) OR EXISTS(
        SELECT FROM public.jkc_ingest_job j
        JOIN public.jkc_ingest_attempt a ON a.job_id=j.id AND a.attempt=j.attempt
        CROSS JOIN public.jkc_ingest_cutover c
        WHERE j.day=p.day AND j.day>=c.cutover_day AND a.state=j.state
          AND p.batch_id='jkc-'||j.id||'-'||j.attempt AND j.result->>'batch_id'=p.batch_id
          AND a.result=j.result AND j.result->'cutover_sha256'=to_jsonb(c.packet_sha256)
          AND a.finished_at=j.updated_at AND j.lease_until IS NULL AND j.due_at<=a.started_at
          AND c.checked_at<=c.imported_at AND c.imported_at<c.expires_at
          AND jsonb_typeof(j.result->'writer_epoch')='string'
          AND j.result->>'writer_epoch' ~ '^[1-9][0-9]{0,18}$'
          AND j.result->'published'=p.meta->'count' AND p.meta->>'batch_id'=p.batch_id
          AND a.started_at>=date_trunc('second',c.imported_at)
          AND p.generated_at BETWEEN a.started_at AND a.finished_at AND a.finished_at<j.deadline
    )"+release+"))";
}

void Queue::finish(const Job& j, Second now, const Outcome& outcome) {
    if (outcome.finalized) return;
    auto db = pool_.acquire();
    Transaction tx(db);
    finish(db,j,now,outcome);
    tx.commit();
}
void Queue::finish(Connection& db,const Job& j,Second now,const Outcome& outcome) {
    if (outcome.finalized) throw std::logic_error("duplicate_finalize");
    writer_fence(db,j.writer_epoch,j.archive_enabled);
    auto retry = outcome.retry ? next_retry(j,now) : std::nullopt;
    std::string state = retry ? "retry" : outcome.state;
    if (!retry && j.kind=="archive" && state!="complete" && state!="partial") state="manual";
    auto result=outcome.counts;
    if (result.is_object()) {
        result.erase("cutover_sha256");
        result.erase("writer_epoch");
    }
    if (!retry && !j.writer_epoch.empty() &&
        (j.kind=="realtime" || j.kind=="estimate" || j.kind=="save_estimate") &&
        (state=="complete" || state=="partial" || state=="confirmed") &&
        !result.value("reused",false) && result.value("batch_id",std::string())==j.batch_id()) {
        // A generation comes only from the original, still-running claim,
        // never from feed metadata or caller-supplied count fields.
        auto proof=db.exec(R"(
           SELECT c.packet_sha256
             FROM public.jkc_ingest_attempt a
             LEFT JOIN public.jkc_ingest_cutover c ON true
            WHERE a.job_id=$1 AND a.attempt=$2 AND a.state='running'
              AND a.result->>'writer_epoch'=$3
              AND (a.result->>'cutover_sha256') IS NOT DISTINCT FROM c.packet_sha256
              AND (c.singleton IS NULL OR (c.cutover_day<=$4::date AND
                     a.started_at>=date_trunc('second',c.imported_at)))
              AND a.started_at<=to_timestamp($5::bigint)
            FOR UPDATE OF a
        )",{to_string(j.id),to_string(j.attempt),j.writer_epoch,j.day,to_string(now)});
        if (proof.size()!=1) throw std::runtime_error("attempt_lost");
        if (auto packet=proof.maybe(0,"packet_sha256")) {
            result["cutover_sha256"]=*packet;
            result["writer_epoch"]=j.writer_epoch;
        }
    }
    const auto encoded=result.dump();
    auto row = db.exec(R"(
        UPDATE jkc_ingest_job SET state=$3,result=$4::jsonb,lease_until=NULL,
            updated_at=to_timestamp($5::bigint),due_at=coalesce(to_timestamp($6::bigint),due_at)
        WHERE id=$1 AND state='running' AND attempt=$2 AND lease_until>to_timestamp($5::bigint)
          AND deadline>to_timestamp($5::bigint)
        RETURNING id
    )",{to_string(j.id),to_string(j.attempt),state,encoded,to_string(now),
        retry ? std::optional<std::string>(to_string(*retry)) : std::nullopt});
    if (row.empty()) throw std::runtime_error("lease_lost");
    auto attempt=db.exec(R"(
        UPDATE jkc_ingest_attempt SET state=$3,result=$4::jsonb,finished_at=to_timestamp($5::bigint)
        WHERE job_id=$1 AND attempt=$2 AND state='running'
    )",{to_string(j.id),to_string(j.attempt),outcome.state,encoded,to_string(now)});
    if (attempt.affected()!=1) throw std::runtime_error("attempt_lost");
#ifdef JKC_CALENDAR_MODULE_ENABLED
    if (outcome.state!="failed")require_day(db,j);
#endif
    writer_fence(db,j.writer_epoch,j.archive_enabled);
}

void issue(Connection& db,const Job& j,std::string_view code,std::string_view source,std::string_view reason) {
    db.exec(R"(
        INSERT INTO jkc_ingest_issue(day,kind,code,source,reason)
        VALUES($1,$2,$3,$4,$5)
        ON CONFLICT(day,kind,code,source) DO UPDATE
        SET reason=excluded.reason, attempts=jkc_ingest_issue.attempts+1,
            resolved_at=NULL,updated_at=clock_timestamp()
    )",{j.day,j.kind,std::string(code),std::string(source),std::string(reason)});
}
void resolved(Connection& db,const Job& j,std::string_view code,std::string_view source) {
    db.exec(R"(
        UPDATE jkc_ingest_issue SET resolved_at=clock_timestamp()
        WHERE day=$1 AND kind=$2 AND code=$3 AND source=$4 AND resolved_at IS NULL
    )",{j.day,j.kind,std::string(code),std::string(source)});
}
void signal(Connection& db,std::string_view day,std::string_view code,std::string_view reason) {
    db.exec(R"(
        -- A changed bar can commit after the archive snapshot but before
        -- its first receipt. Record the producer transaction's time bounds
        -- for this attempt only. Already claimed: never arms a job itself.
        WITH inflight AS (
          INSERT INTO jkc_ingest_recheck(day,code,reason,detected_at,claimed_at)
          SELECT j.day,$2::text,'inflight_daily:jkc-'||j.id||'-'||j.attempt,
                 transaction_timestamp(),clock_timestamp()
            FROM jkc_ingest_job j
           WHERE $3='daily' AND j.kind='archive' AND j.day=$1::date AND j.state='running'
             AND j.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
          ON CONFLICT DO NOTHING
        ), recent AS (
          SELECT state,receipt FROM jkc_archive_revision WHERE trade_date=$1::date
           ORDER BY revision DESC LIMIT 1
        ), prior AS (
          SELECT * FROM recent UNION ALL
          SELECT state,receipt FROM archive_daily WHERE trade_date=$1::date AND NOT EXISTS(SELECT FROM recent)
        )
        INSERT INTO jkc_ingest_recheck(day,code,reason)
        SELECT $1::date,$2::text,$3::text FROM prior p
         WHERE (
               (p.state IN ('manual','failed','partial')
                  AND coalesce(p.receipt->'candidate_missing',p.receipt->'missing_codes') ? $2::text)
            OR ($3='daily' AND p.state IN ('manual','failed','partial','complete')
                  AND p.receipt->'zero_codes' ? $2::text)
            -- A held price-to-zero change has a zero candidate, so it is
            -- absent from candidate_missing. Only a new positive bar can repair it.
            OR ($3='daily' AND p.state='failed' AND p.receipt->>'reason'='prior_price_lost'
                  AND p.receipt->'reasons'->>($2::text)='prior_price_lost'
                  AND p.receipt->'protected_codes' ? $2::text
                  AND EXISTS(SELECT FROM recent))
         )
          AND $1::date>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date) AND (
            ($3='daily' AND EXISTS(SELECT FROM fund_daily d WHERE d.code=$2 AND d.trade_date=$1
                 AND )"+dated_trade_sql+R"(
                 AND d.data_source IN ('tencent_kline','eastmoney_kline') AND d.volume>0))
            OR ($3='verified_zero' AND EXISTS(SELECT FROM jkc_ingest_zero z JOIN jkc_ingest_quote q
                ON q.day=z.day AND q.phase='closing' AND q.batch_id=z.batch_id WHERE z.day=$1 AND z.code=$2))
         )
        ON CONFLICT(day,code,reason) DO UPDATE
          SET claimed_at=NULL,detected_at=clock_timestamp()
          WHERE excluded.reason='daily' AND jkc_ingest_recheck.claimed_at IS NOT NULL
    )",{std::string(day),std::string(code),std::string(reason)});
}

// $1 is the current Shanghai date. Discovery and consumption must see the
// same latest receipt and the newest same-source bar for the target date.
static const std::string& evidence_sql() {
    static const std::string sql=R"(
        WITH recent AS MATERIALIZED (
          SELECT DISTINCT ON (trade_date) trade_date,recorded_at,state,receipt,batch_id
            FROM jkc_archive_revision WHERE trade_date BETWEEN $1::date-7 AND $1::date-1
          AND trade_date>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
           ORDER BY trade_date,revision DESC
        ), latest AS MATERIALIZED (
          SELECT trade_date,recorded_at,receipt FROM recent WHERE state IN ('manual','failed','partial')
          UNION ALL
          SELECT trade_date,updated_at,receipt FROM archive_daily d
           WHERE trade_date BETWEEN $1::date-7 AND $1::date-1 AND state IN ('manual','failed','partial')
          AND trade_date>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
             AND NOT EXISTS(SELECT FROM recent r WHERE r.trade_date=d.trade_date)
        ), raw AS (
          SELECT l.*,coalesce(receipt->'candidate_missing',receipt->'missing_codes') gaps,
                 coalesce(receipt->'pending_info',receipt->'pending_info_codes') absent
            FROM latest l JOIN jkc_archive_authority a ON l.trade_date BETWEEN a.first_day AND a.last_day
        ), gaps AS MATERIALIZED (
          SELECT DISTINCT r.trade_date,r.recorded_at,v.code,
                    coalesce(r.absent ? v.code,false) AS no_name
            FROM raw r CROSS JOIN LATERAL jsonb_array_elements_text(
                CASE WHEN jsonb_typeof(r.gaps)='array' THEN r.gaps ELSE '[]' END) v(code)
           WHERE v.code ~ '^[15][0-9]{5}$'
        ), lost_prices AS MATERIALIZED (
          SELECT r.trade_date,r.recorded_at,m.code
            FROM recent r JOIN jkc_archive_authority a ON r.trade_date BETWEEN a.first_day AND a.last_day
            CROSS JOIN LATERAL jsonb_each_text(
                 CASE WHEN r.state='failed' AND r.receipt->>'reason'='prior_price_lost'
                        AND jsonb_typeof(r.receipt->'reasons')='object'
                      THEN r.receipt->'reasons' ELSE '{}'::jsonb END) m(code,why)
           WHERE m.why='prior_price_lost' AND m.code ~ '^[15][0-9]{5}$'
             AND r.receipt->'protected_codes' ? m.code
        ), revised_prices AS MATERIALIZED (
          SELECT trade_date,recorded_at,code FROM lost_prices
          UNION
          -- A zero is a saved member, not a gap. A later authenticated
          -- bar may supersede it even after a complete archive. Recover
          -- a lost notification using only the latest bounded evidence.
          SELECT r.trade_date,r.recorded_at,z.code
            FROM recent r JOIN jkc_archive_authority a ON r.trade_date BETWEEN a.first_day AND a.last_day
            CROSS JOIN LATERAL jsonb_array_elements_text(
              CASE WHEN jsonb_typeof(r.receipt->'zero_codes')='array'
                   THEN r.receipt->'zero_codes' ELSE '[]'::jsonb END) z(code)
           WHERE r.state IN ('complete','partial') AND r.receipt->'verified'='true'::jsonb
             AND z.code ~ '^[15][0-9]{5}$' AND r.receipt->'codes' ? z.code
             AND r.receipt->'zero_evidence' ? z.code
        ), price_gaps AS (
          SELECT trade_date,recorded_at,code FROM gaps WHERE NOT no_name
          UNION
          SELECT trade_date,recorded_at,code FROM revised_prices
        ), signals AS (
          SELECT g.trade_date,g.code,'name' reason FROM gaps g JOIN fund_info f ON f.code=g.code
           WHERE g.no_name AND f.name ~ '[^[:space:]]'
          UNION ALL
          SELECT g.trade_date,g.code,'daily' FROM price_gaps g JOIN fund_daily d USING(code,trade_date)
           WHERE d.volume>0 AND )"+dated_trade_sql+R"(
             AND d.data_source IN ('tencent_kline','eastmoney_kline')
             AND EXISTS(SELECT FROM LATERAL (
                       SELECT o.first_seen_at,b
                         FROM jkc_ingest_observation o
                        CROSS JOIN LATERAL jsonb_array_elements(
                            CASE WHEN jsonb_typeof(o.sample->'rows')='array' THEN o.sample->'rows' ELSE '[]' END) b
                        WHERE o.code=g.code AND o.source=d.data_source AND o.day BETWEEN g.trade_date AND $1::date
                          AND b->>0=g.trade_date::text
                        ORDER BY o.taken_at DESC,o.first_seen_at DESC FETCH FIRST 1 ROW WITH TIES
                     ) o HAVING bool_and(coalesce(((d.updated_at>g.recorded_at AND o.first_seen_at>g.recorded_at)
                          OR EXISTS(SELECT FROM recent r JOIN jkc_ingest_recheck h
                                  ON h.day=r.trade_date AND h.code=g.code
                                 AND h.reason='inflight_daily:'||r.batch_id
                               WHERE r.trade_date=g.trade_date
                                 AND d.updated_at BETWEEN h.detected_at AND h.claimed_at
                                 AND o.first_seen_at BETWEEN h.detected_at AND h.claimed_at))
                        AND o.b->2=to_jsonb(d.close) AND o.b->5=to_jsonb(d.volume),false)))
          UNION ALL
          SELECT g.trade_date,g.code,'verified_zero' FROM gaps g
            JOIN jkc_ingest_zero z ON z.day=g.trade_date AND z.code=g.code AND z.verified_at>g.recorded_at
            JOIN jkc_ingest_quote q ON q.day=z.day AND q.phase='closing' AND q.batch_id=z.batch_id
        ))";
    return sql;
}

// A marker may corroborate a receipt but is never itself a pending signal.
// Revalidate daily notifications in the same statement as each consumer.
static const std::string& pending_sql() {
    static const std::string sql=evidence_sql()+R"(, eligible AS MATERIALIZED (
          SELECT r.day,r.code,r.reason,r.detected_at FROM jkc_ingest_recheck r
           WHERE r.claimed_at IS NULL AND r.reason IN ('name','verified_zero','daily')
             AND r.day BETWEEN $1::date-7 AND $1::date-1
             AND r.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
             AND (r.reason<>'daily' OR EXISTS (
                SELECT FROM signals v WHERE v.trade_date=r.day AND v.code=r.code AND v.reason='daily'))
        )
    )";
    return sql;
}

void Queue::recheck(Second now) {
    auto db = pool_.acquire();
    Transaction tx(db);
    writer_fence(db,writer_,archives_);
    db.exec("UPDATE jkc_ingest_fact SET available_at=clock_timestamp() WHERE available_at IS NULL");
    db.exec("UPDATE jkc_ingest_observation SET available_at=clock_timestamp() WHERE available_at IS NULL");
    if (!archives_) {writer_fence(db,writer_,archives_);tx.commit();return;}
    // Terminal legacy/CLI receipts are not restart requests. Only a later
    // matching name, independently verified zero or positive dated bar can
    // reopen one of their explicitly named gaps. Never scan all fund_daily.
    db.exec(evidence_sql()+R"(, pending AS (
          INSERT INTO jkc_ingest_issue(day,kind,code,source,reason)
          SELECT g.trade_date,'archive',g.code,'name','pending_info'
            FROM gaps g LEFT JOIN fund_info f ON f.code=g.code
            WHERE g.no_name AND NOT coalesce(f.name ~ '[^[:space:]]',false)
          ON CONFLICT DO NOTHING
        )
        INSERT INTO jkc_ingest_recheck(day,code,reason)
        SELECT trade_date,code,reason FROM signals
        ON CONFLICT(day,code,reason) DO UPDATE
           SET claimed_at=NULL,detected_at=clock_timestamp()
         WHERE excluded.reason='daily' AND jkc_ingest_recheck.claimed_at IS NOT NULL
           AND EXISTS (SELECT FROM price_gaps p WHERE p.trade_date=excluded.day
                       AND p.code=excluded.code AND p.recorded_at>jkc_ingest_recheck.detected_at)
    )",{day_of(now)});
    // Detect late arrival from a different process, including the old info writer.
    db.exec(R"(
        INSERT INTO jkc_ingest_recheck(day,code,reason)
        SELECT i.day,i.code,'name'
          FROM jkc_ingest_issue i JOIN fund_info f USING(code)
         WHERE i.kind='archive' AND i.source='name' AND i.resolved_at IS NULL
           AND i.day BETWEEN $1::date-7 AND $1::date AND f.name ~ '[^[:space:]]'
          AND i.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
         ON CONFLICT DO NOTHING
    )",{day_of(now)});
    db.exec(pending_sql()+R"(
        INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
        SELECT DISTINCT 'archive',r.day,30600,to_timestamp($2::bigint),to_timestamp($2::bigint)+interval '1 day',3
          FROM eligible r
          JOIN trade_calendar c ON c.trade_date=r.day AND c.is_trading
          JOIN jkc_archive_authority a ON r.day BETWEEN a.first_day AND a.last_day
         WHERE r.reason IN ('verified_zero','name','daily')
          AND r.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
           AND r.day>=(to_timestamp($2::bigint) AT TIME ZONE 'Asia/Shanghai')::date-7
           AND to_timestamp($2::bigint)>=(r.day+1+TIME '08:30') AT TIME ZONE 'Asia/Shanghai'
           AND (EXISTS(SELECT FROM jkc_ingest_roster z WHERE z.day=r.day)
             OR EXISTS(SELECT FROM archive_daily l WHERE l.trade_date=r.day AND l.state IN ('manual','failed','partial'))
             OR EXISTS(SELECT FROM jkc_archive_revision v WHERE v.trade_date=r.day))
        ON CONFLICT DO NOTHING
    )",{day_of(now),to_string(now)});
    db.exec(R"(
        INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget)
        SELECT 'repair',$1::date,0,to_timestamp($2::bigint),
               ($1::date+1)::timestamp AT TIME ZONE 'Asia/Shanghai',2
         WHERE EXISTS(SELECT FROM jkc_ingest_issue i JOIN jkc_archive_authority a
                ON i.day BETWEEN a.first_day AND a.last_day LEFT JOIN fund_info f ON f.code=i.code
                WHERE i.kind='archive' AND i.source='name' AND i.day BETWEEN $1::date-7 AND $1::date-1
                  AND i.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
                  AND i.resolved_at IS NULL AND NOT coalesce(f.name ~ '[^[:space:]]',false))
        ON CONFLICT DO NOTHING
    )",{day_of(now),to_string(now)});
    // A finite new chance per witnessed change, not an unbounded restart loop.
    // Signals arriving during an in-flight submission remain unclaimed.
    db.exec(pending_sql()+R"(
        , armed AS (
          UPDATE jkc_ingest_job j SET state='retry',due_at=to_timestamp($2::bigint),
              budget=GREATEST(budget,attempt+1),
              deadline=GREATEST(deadline,to_timestamp($2::bigint)+interval '1 hour'),
              updated_at=to_timestamp($2::bigint)
           WHERE kind='archive' AND (state IN ('partial','manual','failed','retry','expired')
                    OR (state='complete' AND EXISTS(SELECT FROM eligible n
                        WHERE n.day=j.day AND n.reason='daily')))
             AND j.day>=(to_timestamp($2::bigint) AT TIME ZONE 'Asia/Shanghai')::date-7
             AND j.day>=coalesce((SELECT cutover_day FROM public.jkc_ingest_cutover),'-infinity'::date)
             AND to_timestamp($2::bigint)>=(j.day+1+TIME '08:30') AT TIME ZONE 'Asia/Shanghai'
             AND EXISTS(SELECT FROM trade_calendar t WHERE t.trade_date=j.day AND t.is_trading)
             AND attempt<12 AND EXISTS(SELECT FROM jkc_archive_authority a WHERE j.day BETWEEN a.first_day AND a.last_day)
             AND EXISTS (SELECT FROM eligible s WHERE s.day=j.day AND s.reason IN ('daily','name','verified_zero'))
           RETURNING day
        )
        UPDATE jkc_ingest_recheck r SET claimed_at=to_timestamp($2::bigint)
        FROM armed JOIN eligible e ON e.day=armed.day
        WHERE (r.day,r.code,r.reason,r.detected_at)=(e.day,e.code,e.reason,e.detected_at)
          AND r.claimed_at IS NULL AND r.reason IN ('daily','name','verified_zero')
    )",{day_of(now),to_string(now)});
    writer_fence(db,writer_,archives_);
    tx.commit();
}
} // namespace jkc::ingest
