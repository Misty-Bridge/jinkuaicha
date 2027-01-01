#ifdef JKC_CALENDAR_MODULE_ENABLED
#include "certified.hpp"
#endif
#include "jkc/ingest/takeover.hpp"
#include <map>
#include <set>

namespace jkc::ingest {
namespace {
using std::string;
using View=std::string_view;
void require(bool ok,const char* reason){if (!ok)throw CutoverError(reason);}
bool hash_text(View s) {
    return s.size()==64 && s.find_first_not_of("0123456789abcdef")==s.npos &&
           s.find_first_not_of('0')!=s.npos;
}
void fields(const Json& obj,std::initializer_list<const char*> keys) {
    require(obj.is_object() && keys.size()==obj.size(),"cutover_shape");
    for (auto k:keys)require(obj.contains(k),"cutover_shape");
}
const string& text(const Json& v) {
    require(v.is_string(),"cutover_type");
    return v.get_ref<const string&>();
}
Second instant(const Json& v) {
    const auto& raw=text(v);
    try {
        if (raw.size()==25) {
            auto t=parse_time(raw);
            if (iso_time(t)==raw) return t;
        }
    } catch (const std::exception&) {}
    throw CutoverError("cutover_time");
}
const std::map<string,string> legacy={
    {"scan","scan_codes"},{"info","fetch_info"},{"holdings","fetch_holdings"},
    {"nav","fetch_nav"},{"maintenance","slow_query"},{"realtime","fetch_realtime"},
    {"estimate","est_nav"},{"save_estimate","save_est_nav"},{"history","fetch_kline"}
};
Json build(Connection& db,const string& day) {
    require(iso_day(day),"cutover_day");
    auto row=db.exec("SELECT is_trading FROM trade_calendar WHERE trade_date=$1::date",{day});
    require(row.size()==1 && row.maybe(0,"is_trading").has_value(),"cutover_calendar");
    bool trading=row.get(0,"is_trading")=="t";
#ifdef JKC_CALENDAR_MODULE_ENABLED
    auto proof=attest(db,day,true);
    require(proof.ok() && proof.trading==trading &&
            !(day.ends_with("-12-31") && proof.upcoming=="calendar_unavailable"),"cutover_calendar_conflict");
    require(month_coverage(db,day).at("partition_ok")==true,"cutover_partition");
#endif
    Json jobs=Json::array();
    for (auto& j:plan_day(day,trading)) jobs.push_back({{"kind",j.kind},{"slot",j.slot},
        {"due_at",iso_time(j.due)},{"deadline",iso_time(j.deadline)},{"budget",j.budget}});
    Json result={{"day",day},{"timezone","Asia/Shanghai"},{"trading",trading},{"planned",std::move(jobs)}};
    auto digest=sha256(result.dump());
    result["plan_sha256"]=digest;
    return result;
}
struct Packet {
    Json raw,completed=Json::array();
    string digest;
    Second stopped=0,checked=0,expiry=0,retry_end=0;
    std::int64_t watermark=0;
    void fresh(Second now) const {
        require(stopped<=checked && checked<=now && now-checked<=120 && now<expiry &&
                expiry-stopped<=300 && day_of(now)==text(raw.at("day")) &&
                day_of(stopped)==day_of(now) && day_of(checked)==day_of(now) && day_of(expiry)==day_of(now),
                "cutover_stale");
        require(!retry_end || now<retry_end,"cutover_retry_expired");
    }
    Packet(View bytes,const string& day,Second now) {
        require(!bytes.empty() && bytes.size()<=131072 && !bytes.starts_with("\xef\xbb\xbf") &&
                bytes.find('\0')==bytes.npos,"cutover_input");
        try {raw=strict_json(bytes);} catch(const std::exception&) {throw CutoverError("cutover_json");}
        fields(raw,{"schema","day","timezone","plan_sha256","stopped_at","checked_at","expires_at",
                    "legacy_sha256","legacy_active","inflight","pending","writers","slots","legacy_log_id"});
        const auto& id=raw.at("legacy_log_id");
        require(id.is_number_integer() && (id.is_number_unsigned()?
                id.get<std::uint64_t>()<=std::uint64_t(INT64_MAX):id.get<std::int64_t>()>=0),"cutover_log_boundary");
        watermark=id.get<std::int64_t>();
        require(raw.at("schema")=="jkc.worker.cutover.v2" && raw.at("timezone")=="Asia/Shanghai" &&
                raw.at("day")==day && day_of(now)==day,"cutover_day");
        require(hash_text(text(raw.at("legacy_sha256"))) && hash_text(text(raw.at("plan_sha256"))),
                "cutover_digest");
        require(raw.at("legacy_active")==false && raw.at("legacy_active").is_boolean(),"cutover_active");
        for (auto k:{"inflight","pending","writers"})
            require(raw.at(k).is_number_integer() && raw.at(k)==0,"cutover_busy");
        stopped=instant(raw.at("stopped_at"));
        checked=instant(raw.at("checked_at"));
        expiry=instant(raw.at("expires_at"));
        fresh(now);
        require(raw.at("slots").is_array() && raw.at("slots").size()<=64,"cutover_slots");
        digest=sha256(bytes);
    }
    void match(const Json& plan) {
        require(plan.at("plan_sha256")==raw.at("plan_sha256"),"cutover_plan");
        using Key=std::pair<string,int>;
        std::map<Key,const Json*> expected;
        const auto day=midnight(text(plan.at("day")));
        for (const auto& j:plan.at("planned")) {
            const auto& kind=text(j.at("kind"));
            if (!legacy.contains(kind)) continue;
            auto slot=j.at("slot").get<int>();
            // The old scheduler fired at the boundary, even when the new
            // quote is intentionally delayed a few seconds for source freshness.
            if (day+slot<=stopped && stopped<instant(j.at("deadline")))
                require(expected.emplace(Key{kind,slot},&j).second,"cutover_plan");
        }
        std::set<string> seen;
        for (const auto& item:raw.at("slots")) {
            fields(item,{"kind","slot","legacy_kind","due_at","deadline","state","observed_at","evidence_sha256"});
            const auto& kind=text(item.at("kind"));
            const auto& n=item.at("slot");
            require(n.is_number_integer() && n>=0 && n<86400,"cutover_slot");
            auto k=Key{kind,n.get<int>()};
            auto it=expected.find(k);
            require(it!=expected.end(),"cutover_slot");
            const auto& j=*it->second;
            require(item.at("legacy_kind")==legacy.at(kind) && item.at("due_at")==j.at("due_at") &&
                    item.at("deadline")==j.at("deadline"),"cutover_mismatch");
            auto observed=instant(item.at("observed_at"));
            require(observed>=day+k.second && observed>=stopped && observed<=checked,"cutover_clock");
            const auto& evidence=text(item.at("evidence_sha256"));
            require(hash_text(evidence) && seen.insert(evidence).second,"cutover_evidence");
            const auto& state=item.at("state");
            // A drained NAV dispatch may have a committed subset. Preserve the
            // legacy outcome as partial; do not reissue the whole request.
            if (state=="complete" || (kind=="nav" && state=="partial")) {
                auto preserved=item;
                preserved["budget"]=j.at("budget");
                completed.push_back(std::move(preserved));
            } else {
                require(state=="unattempted" || state=="failed_retryable","cutover_unresolved");
                auto deadline=instant(j.at("deadline"));
                if (!retry_end || deadline<retry_end) retry_end=deadline;
            }
            expected.erase(it);
        }
        require(expected.empty(),"cutover_missing");
    }
};
struct Prior {
    string day,state,stamp{};
    bool operator==(const Prior&) const=default;
};
Prior prior_state(Connection& db,const string& day,[[maybe_unused]] Second stopped) {
    // Only market ledger states are read. A terminal earlier CLI revision
    // cannot authorize the replay of an old trading day.
    auto row=db.exec(R"(
        WITH market AS (
            SELECT max(trade_date) AS d FROM trade_calendar
             WHERE trade_date BETWEEN $1::date-30 AND $1::date-1 AND is_trading
        ), recent AS (
            SELECT DISTINCT ON (trade_date) trade_date,state FROM jkc_archive_revision
             WHERE trade_date BETWEEN $1::date-30 AND $1::date-1
             ORDER BY trade_date,revision DESC
        )
        SELECT m.d,
          (SELECT count(*) FROM trade_calendar WHERE trade_date BETWEEN m.d AND $1::date)
             =($1::date-m.d+1) AS calendar_ok,
          coalesce(r.state,a.state) state,a.state AS original,
          NOT EXISTS(SELECT FROM archive_daily x WHERE x.trade_date BETWEEN $1::date-30 AND $1::date
                    AND x.state IN ('queued','running')) AS drained
        FROM market m LEFT JOIN recent r ON r.trade_date=m.d
          LEFT JOIN archive_daily a ON a.trade_date=m.d
    )",{day});
    require(row.size()==1 && row.maybe(0,"calendar_ok")=="t","cutover_calendar");
    require(row.get(0,"drained")=="t","cutover_archive_busy");
    auto state=row.maybe(0,"state");
#ifdef JKC_CALENDAR_MODULE_ENABLED
    // Keep an independently verified partial repair attached to the original
    // terminal manual decision. The receipt and both rosters are checked below.
    if (state=="partial" && row.maybe(0,"original")=="manual")state=string("manual");
#endif
    require(state=="complete" || state=="manual","cutover_archive_unsettled");
    Prior prior{row.get(0,"d"),*state};
#ifdef JKC_CALENDAR_MODULE_ENABLED
    PriorEvidence proof;
    require(recorded_prior_ok(db,day,&proof,stopped),"cutover_archive_conflict");
    prior.stamp=std::move(proof.stamp);
#endif
    return prior;
}
void check_stopped(Connection& db,const Packet& packet) {
    require(!legacy_blocked(db,packet.stopped,packet.watermark),"cutover_legacy_resumed");
}
void check_seed(Connection& db,const Json& plan,const Packet& p,Second now) {
    auto row=db.exec(R"(
        SELECT FROM jsonb_to_recordset($1::jsonb) x(kind text,slot int,due_at timestamptz,
                                                deadline timestamptz,budget int)
          LEFT JOIN jkc_ingest_job j ON j.day=$2::date AND j.kind=x.kind AND j.slot=x.slot
         WHERE x.kind<>'archive' AND x.deadline>to_timestamp($3::bigint)
           AND (j.id IS NULL OR j.due_at<>x.due_at OR j.deadline<>x.deadline OR j.budget<>x.budget
                OR j.attempt<>0 OR j.state<>CASE WHEN $4::jsonb @> jsonb_build_array(jsonb_build_object(
                    'kind',x.kind,'slot',x.slot)) THEN 'retained' ELSE 'ready' END)
        LIMIT 1
    )",{plan.at("planned").dump(),text(plan.at("day")),std::to_string(now),p.completed.dump()});
    require(row.empty(),"cutover_seed");
}
void retained_ok(Connection& db) {
    auto result=db.exec(R"(
        SELECT FROM public.jkc_ingest_cutover c CROSS JOIN LATERAL jsonb_array_elements(c.slots) s
          LEFT JOIN jkc_ingest_job j ON j.day=c.cutover_day AND j.kind=s->>'kind' AND j.slot=(s->>'slot')::int
         WHERE s->>'state' IN ('complete','partial') AND (
              (s->>'state'='partial' AND (s->>'kind'<>'nav' OR j.result->>'legacy_outcome' IS DISTINCT FROM 'partial')) OR
              j.id IS NULL OR j.state<>'retained' OR j.attempt<>0 OR j.lease_until IS NOT NULL
              OR j.due_at<>(s->>'due_at')::timestamptz OR j.deadline<>(s->>'deadline')::timestamptz
              OR j.result->>'reason' IS DISTINCT FROM 'legacy_owner'
              OR j.result->>'packet_sha256' IS DISTINCT FROM c.packet_sha256
              OR j.result->>'legacy_kind' IS DISTINCT FROM s->>'legacy_kind'
              OR j.result->>'evidence_sha256' IS DISTINCT FROM s->>'evidence_sha256')
         LIMIT 1
    )");
    require(result.empty(),"cutover_receipt");
}
void save(Connection& db,const Packet& input,const Prior& prior) {
    auto& d=input.raw;
    auto written=db.exec(R"(
        INSERT INTO public.jkc_ingest_cutover(cutover_day,packet_sha256,plan_sha256,legacy_sha256,
               stopped_at,checked_at,expires_at,previous_day,previous_state,slots,legacy_log_id)
        VALUES($1,$2,$3,$4,$5,$6,$7,$8,$9,$10::jsonb,$11)
    )",{text(d.at("day")),input.digest,text(d.at("plan_sha256")),text(d.at("legacy_sha256")),
        text(d.at("stopped_at")),text(d.at("checked_at")),text(d.at("expires_at")),prior.day,
        prior.state,d.at("slots").dump(),std::to_string(input.watermark)});
    require(written.affected()==1,"cutover_registration");
    auto held=db.exec(R"(
        INSERT INTO jkc_ingest_job(kind,day,slot,due_at,deadline,budget,state,attempt,result)
        SELECT kind,$1::date,slot,due_at,deadline,budget,'retained',0,
               jsonb_build_object('reason','legacy_owner','packet_sha256',$2::text,
                                  'legacy_kind',legacy_kind,'evidence_sha256',evidence_sha256)
               || CASE WHEN state='partial' THEN jsonb_build_object('legacy_outcome','partial') ELSE '{}'::jsonb END
          FROM jsonb_to_recordset($3::jsonb) x(kind text,slot integer,due_at timestamptz,deadline timestamptz,
               budget integer,legacy_kind text,evidence_sha256 text,state text)
    )",{text(d.at("day")),input.digest,input.completed.dump()});
    require(held.affected()==input.completed.size(),"cutover_registration");
}
}

Json cutover_plan(Pool& pool,const string& day) {
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION READ ONLY");
    auto plan=build(db,day);
    tx.commit();
    return plan;
}

Json take_over(Pool& pool,const string& day,View bytes,const Clock& clock,
               const std::optional<string>& expected) {
    auto now=clock();
    Packet input(bytes,day,now);
    string epoch;
    if (expected) {
        require(hash_text(*expected) && input.digest==*expected,"cutover_digest");
        validate_writer(pool,false);
        epoch=enter_writer(pool);
    }
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec(expected?"SET TRANSACTION ISOLATION LEVEL READ COMMITTED":
                     "SET TRANSACTION ISOLATION LEVEL READ COMMITTED, READ ONLY");
    limit_waits(db,1500,150);
    if (expected) {
        require(db.exec("SELECT pg_try_advisory_xact_lock(1246446381,4) held").get(0,"held")=="t",
                "cutover_fence");
        writer_fence(db,epoch,false);
#ifdef JKC_CALENDAR_MODULE_ENABLED
        // archive::record in storage/archive.cpp claims an exclusive (date)
        // lock before changing either prices or a revision. Take shared
        // transaction locks only on actual takeover, never a routine poll.
        // The current date itself is also a boundary until seed completes.
        auto locks=db.exec(R"(
            SELECT bool_and(pg_try_advisory_xact_lock_shared(
                     1246446371,($1::date-date '2000-01-01')-n)) AS held
              FROM generate_series(0,30) AS g(n)
        )",{day});
        require(locks.get(0,"held")=="t","cutover_archive_busy");
#endif
    }
    auto plan=build(db,day);
    input.match(plan);
    input.fresh(now);
    check_stopped(db,input);
    auto earlier=db.exec("SELECT cutover_day,packet_sha256,previous_day,previous_state FROM public.jkc_ingest_cutover LIMIT 2");
    bool replay=!earlier.empty();
    Prior prior;
    if (replay) {
        require(earlier.size()==1 && earlier.get(0,"cutover_day")==day &&
                earlier.get(0,"packet_sha256")==input.digest,"cutover_conflict");
        prior={earlier.get(0,"previous_day"),earlier.get(0,"previous_state")};
#ifdef JKC_CALENDAR_MODULE_ENABLED
        auto current=prior_state(db,day,input.stopped);
        require(current.day==prior.day && current.state==prior.state,"cutover_changed");
        prior=std::move(current);
#endif
        retained_ok(db);
    } else {
        require(db.exec("SELECT FROM jkc_ingest_job LIMIT 1").empty(),"cutover_prior_jobs");
        prior=prior_state(db,day,input.stopped);
        if (expected) {
            save(db,input,prior);
            seed_jobs(db,now,false);
            check_seed(db,plan,input,now);
            check_stopped(db,input);
            retained_ok(db);
            require(prior_state(db,day,input.stopped)==prior && build(db,day)==plan,"cutover_changed");
        }
    }
    auto last=clock();
    require(last>=now,"cutover_clock");
    input.fresh(last);
    check_stopped(db,input);
#ifdef JKC_CALENDAR_MODULE_ENABLED
    require(prior_state(db,day,input.stopped)==prior && build(db,day)==plan,"cutover_changed");
#endif
    if (expected) writer_fence(db,epoch,false);
    auto committing=clock();
    require(committing>=last,"cutover_clock");
    input.fresh(committing);
    tx.commit();
    return {{"state",replay?"idempotent":expected?"settled":"reviewed"},{"day",day},
            {"packet_sha256",input.digest},{"plan_sha256",plan.at("plan_sha256")},
            {"previous_day",prior.day},{"previous_state",prior.state},{"retained",input.completed.size()},
            {"eligible",input.raw.at("slots").size()-input.completed.size()},
            {"applied",bool(expected) && !replay},{"archive_enabled",false}};
}

void require_cutover(Pool& pool,const string& epoch,View expected,Second now,bool archives) {
    require(hash_text(expected) && !epoch.empty(),"cutover_required");
    auto db=pool.acquire();
    Transaction tx(db);
    writer_fence(db,epoch,archives);
    auto r=db.exec(R"(
        SELECT singleton
          FROM public.jkc_ingest_cutover WHERE singleton AND cutover_day<=$1 AND
          packet_sha256=$2 AND checked_at<=to_timestamp($3::bigint)
    )",{day_of(now),string(expected),std::to_string(now)});
    require(r.size()==1,"cutover_required");
    registered_legacy_check(db);
#ifdef JKC_CALENDAR_MODULE_ENABLED
    require(attest(db,day_of(now),true).ok(),"cutover_calendar_conflict");
    require(recorded_prior_ok(db,day_of(now)),"cutover_archive_conflict");
#endif
    retained_ok(db);
    writer_fence(db,epoch,archives);
    tx.commit();
}
} // namespace jkc::ingest
