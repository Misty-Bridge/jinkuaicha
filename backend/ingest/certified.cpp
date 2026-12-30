#include "certified.hpp"
#include "jkc/ingest/source.hpp"
#include "jkc/ingest/basic.hpp"
#include "calendar.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <mutex>
#include <set>

namespace jkc::ingest {
namespace {
using std::string;
using namespace std::chrono;
namespace cal=jkc::calendar;
struct Proof {
    string token,days;
    cal::Millis verified{};
};
// Four small entries store only re-parsed public schedules. A fresh SQL
// snapshot ALWAYS rereads every relevant day and checks current ACLs. A
// release row change, relation replacement or restart replays both originals.
std::mutex cache_lock;
std::array<Proof,4> proof_cache;
string decode(const string& hex) {
    cal::require(hex.size()>=1000 && hex.size()<=1048576 && hex.size()%2==0,"calendar_body");
    string result;
    result.reserve(hex.size()/2);
    for (auto i=hex.data();i!=hex.data()+hex.size();i+=2) {
        unsigned value=0;
        auto r=std::from_chars(i,i+2,value,16);
        cal::require(r.ec==std::errc() && r.ptr==i+2,"calendar_body");
        result.push_back(static_cast<char>(value));
    }
    return result;
}
Proof replay(int y,const string& token,const string& version,const Json& doc,
             const string& sh,const string& sz,cal::Millis now) {
    auto verified=cal::verify(doc,y,version,now);
    auto raw=[&](const char* name,const string& bytes) {
        const auto& identity=doc.at("sources").at(name);
        return cal::Raw{identity.at("url").get<string>(),decode(bytes),identity.at("fetched_ms").get<cal::Millis>()};
    };
    auto a=raw("sse",sh),b=raw("szse",sz);
    cal::require(cal::reconcile(y,a,b,verified.verified_ms)==doc,"calendar_originals");
    Proof proof{token,{},verified.verified_ms};
    for (auto d=cal::as_day(y);d<cal::as_day(y+1);d+=days(1))
        proof.days+=verified.days.at(cal::ymd(d)).get<bool>()?'1':'0';
    return proof;
}
struct Checked {
    Proof schedule;
    string reason;
};
Checked year_guard(Connection& db,int y) {
    if (y<2026 || y>2100) return {{},"calendar_unsupported"};
    auto now=cal::clock_ms();
    Proof prior;
    auto idx=static_cast<unsigned>(y)%proof_cache.size();
    {
        std::scoped_lock lock(cache_lock);
        prior=proof_cache[idx];
    }
    // A primary key on trade_date makes the ordered bit sequence injective:
    // the year has exactly 365/366 possible positions and no duplicate dates.
    // Hash both originals and the manifest, never trust a self-declared pin.
    auto row=db.exec(R"(
       WITH cert AS MATERIALIZED (
        SELECT r.version,r.manifest,r.sse_body,r.szse_body,
            concat_ws(':',r.trade_year,r.version,encode(sha256(convert_to(r.manifest::text,'UTF8')),'hex'),
                      encode(sha256(r.sse_body),'hex'),encode(sha256(r.szse_body),'hex')) token,
            NOT has_any_column_privilege('public.jkc_calendar_release','INSERT,UPDATE')
             AND NOT has_table_privilege('public.jkc_calendar_release','DELETE,TRIGGER,TRUNCATE')
             AND NOT has_any_column_privilege('public.trade_calendar','INSERT,UPDATE')
             AND NOT has_table_privilege('public.trade_calendar','DELETE,TRIGGER,TRUNCATE') scoped
        FROM public.jkc_calendar_release r WHERE trade_year=$1::int
       ), observed AS (
         SELECT CASE WHEN count(*)=count(DISTINCT trade_date) THEN
                   string_agg(CASE WHEN is_trading THEN '1' WHEN NOT is_trading THEN '0' ELSE '?' END,
                           '' ORDER BY trade_date) END AS bits
         FROM public.trade_calendar WHERE trade_date>=make_date($1::int,1,1)
            AND trade_date<make_date($1::int+1,1,1)
       )
       SELECT token,version,scoped,bits,
            CASE WHEN token<>$2 THEN manifest END AS doc,
            CASE WHEN token<>$2 THEN encode(sse_body,'hex') END AS sh,
            CASE WHEN token<>$2 THEN encode(szse_body,'hex') END AS sz
         FROM observed LEFT JOIN cert ON true
    )",{std::to_string(y),prior.token});
    if (row.size()!=1) return {{},"calendar_proof"};
    auto token=row.maybe(0,"token");
    if (!token) return {{},row.maybe(0,"bits")?"calendar_unregistered":"calendar_unavailable"};
    if (row.get(0,"scoped")!="t") return {{},"calendar_scope"};
    if (prior.token!=*token) {
        try {
            prior=replay(y,*token,row.get(0,"version"),row.json(0,"doc"),
                         row.get(0,"sh"),row.get(0,"sz"),now);
        } catch(const std::exception&) {return {{},"calendar_proof"};}
        std::scoped_lock lock(cache_lock);
        proof_cache[idx]=prior;
    }
    if (prior.verified<=0 || prior.verified>now) return {{},"calendar_proof"};
    if (row.maybe(0,"bits")!=prior.days) return {{},"calendar_conflict"};
    return {std::move(prior),{}};
}
// The old handler and the correction writer both retain every member of the
// previous denominator. The counts alone cannot prove that the same codes
// survived a correction. Optional fields of older receipts are checked when
// present; no receipt is ever constructed on behalf of an earlier writer.
using Codes=std::set<string>;
struct Book { Codes saved,expected,universe,prices; };
bool extend(Codes& set,const Json& list) {
    if (!list.is_array() || list.size()>100000) return false;
    for (const auto& item:list) {
        const auto& code=item.get_ref<const string&>();
        if (!valid_code(code) || !set.insert(code).second) return false;
    }
    return set.size()<=100000;
}
bool includes(const Codes& set,const Codes& part) {
    return std::includes(set.begin(),set.end(),part.begin(),part.end());
}
bool receipt_ok(Book& b,const Json& body,const string& day,const string& state,
                const string& expected,const string& saved) {
    if (!body.is_object() || body.value("trade_date",day)!=day ||
        body.at("expected").dump()!=expected || body.at("saved").dump()!=saved ||
        !extend(b.saved,body.at("codes")) || std::to_string(b.saved.size())!=saved) return false;
    b.expected=b.saved;
    if (!extend(b.expected,body.at("missing_codes")) || b.expected.empty() ||
        std::to_string(b.expected.size())!=expected) return false;
    const auto total=b.expected.size(),n=b.saved.size();
    auto same_count=[&](const char* k,std::size_t v) {
        return !body.contains(k) || body.at(k).dump()==std::to_string(v);
    };
    if (!same_count("failed",total-n) || (body.contains("partial") && body.at("partial")!=(n<total)))
        return false;
    if (body.contains("expected_codes")) {
        Codes explicit_set;
        if (!extend(explicit_set,body.at("expected_codes")) || explicit_set!=b.expected)return false;
    }
    b.universe=b.expected;
    if (body.contains("excluded")) {
        const auto& excluded=body.at("excluded");
        if (!excluded.is_object())return false;
        for (const auto& [key,reason]:excluded.items()) {
            if (reason.is_array()) {
                if (!extend(b.universe,reason))return false;
            } else if (!valid_code(key) || !reason.is_string() || !b.universe.insert(key).second)
                return false;
        }
    }
    if (!same_count("universe",b.universe.size()))return false;
    Codes zeros;
    if (body.contains("zero_codes") && !extend(zeros,body.at("zero_codes")))return false;
    if (!includes(b.saved,zeros) || !same_count("price_saved",n-zeros.size()))return false;
    if (!zeros.empty()) {
        // A pre-zero receipt may have none of the three fields. Once even
        // one zero is claimed, a count and a per-code proof are mandatory.
        const auto& claimed=body.at("zero_codes");
        if (!body.contains("price_saved") || !body.contains("zero_evidence") ||
            !std::is_sorted(claimed.begin(),claimed.end()))return false;
    }
    // r2a omitted the three zero fields. Those successful saved rows were
    // positive trades. Later evidence may promote a zero, never the reverse.
    b.prices=b.saved;
    for(const auto& code:zeros)b.prices.erase(code);
    for (auto key:{"pending_info_codes","pending_info"}) if (body.contains(key)) {
        Codes pending;
        if (!extend(pending,body.at(key)) || !includes(b.expected,pending))return false;
        for (const auto& code:pending)if (b.saved.contains(code))return false;
    }
    if (body.contains("zero_evidence")) {
        const auto& evidence=body.at("zero_evidence");
        if (!evidence.is_object() || evidence.size()!=zeros.size())return false;
        for (const auto& key:zeros)
            if (!evidence.contains(key) || !evidence.at(key).is_object() || evidence.at(key).empty())return false;
    }
    if (state=="manual")return true;
    if (state=="failed")return n==0 && zeros.empty();
    return (state=="complete" ? n==total : state=="partial" && n<total) &&
           (!body.contains("coverage_ok") || body.at("coverage_ok")==true) &&
           meets95(n-zeros.size(),total);
}

bool retains(const Book& next,const Book& before) {
    return includes(next.expected,before.expected) && includes(next.saved,before.saved) &&
           includes(next.universe,before.universe) && includes(next.prices,before.prices);
}
bool legacy_chain(const Book& last,const Json& body,const string& day) {
    if (!body.contains("prior_receipts"))return true;
    const auto& history=body.at("prior_receipts");
    // r2c1 stores only the previous attempts, flattened and bounded by the
    // original three-attempt budget. These are independent of CLI revisions.
    if (!history.is_array() || history.size()>2)return false;
    Book prior;
    for (const auto& record:history) {
        Book step;
        if (!record.is_object() || record.contains("prior_receipts") || record.at("partial")!=true ||
            record.at("coverage_ok")!=true || record.at("refreshed")!=true ||
            !receipt_ok(step,record,day,"partial",record.at("expected").dump(),record.at("saved").dump()) ||
            !retains(step,prior))return false;
        prior=std::move(step);
    }
    return retains(last,prior);
}
} // namespace
DayProof attest(Connection& db,const string& day,bool look_ahead) {
    if (!iso_day(day))return {{},"calendar_day",{}};
    auto eligible=db.exec(R"(
       SELECT NOT EXISTS (SELECT FROM unnest(ARRAY['trade_year','version','manifest','sse_body','szse_body']) a(k)
                    WHERE NOT has_column_privilege(c.oid,k,'SELECT'))
              AND NOT has_column_privilege(c.oid,'installed_at','SELECT')
              AND NOT has_any_column_privilege(to_regclass('public.jkc_calendar_probe'),'INSERT,UPDATE,SELECT')
              AND NOT has_table_privilege(to_regclass('public.jkc_calendar_probe'),'DELETE,TRIGGER,TRUNCATE') AS granted
         FROM pg_class c
        WHERE c.oid=to_regclass('public.jkc_calendar_release') AND c.relkind='r'
              AND c.relpersistence='p' AND NOT c.relrowsecurity
    )");
    if(eligible.empty() || eligible.maybe(0,"granted")!="t")return {{},"calendar_scope",{}};
    auto year=std::stoi(day.substr(0,4));
    auto d=cal::as_day(year,std::stoi(day.substr(5,2)),std::stoi(day.substr(8,2)));
    auto current=year_guard(db,year);
    if (!current.reason.empty())return {{},current.reason,{}};
    if(year>2026 && d-cal::as_day(year)<days(30)) {
        auto prior=year_guard(db,year-1);
        if(!prior.reason.empty())return {{},"calendar_previous",{}};
    }
    auto index=std::size_t((d-cal::as_day(year)).count());
    DayProof result{current.schedule.days.at(index)=='1',{},{}};
    if (look_ahead && d>=cal::as_day(year,12)) {
        auto next=year_guard(db,year+1);
        result.upcoming=next.reason.empty()?"verified":next.reason;
        // Before publication there is no following-year authority. A worker
        // already in charge must still run December maintenance. Existing
        // unsigned dates or disagreements must never authorize a release.
        if (!next.reason.empty() && next.reason!="calendar_unavailable")
            result.fault="calendar_upcoming";
    }
    return result;
}
bool permitted(Connection& db,const Job& j) {
    if (j.kind=="maintenance")return true;
    auto cert=attest(db,j.day);
    if (!cert.ok())return false;
    if (j.kind=="nav" || j.kind=="info" || j.kind=="scan" || j.kind=="holdings")return true;
    return *cert.trading;
}
void require_day(Connection& db,const Job& job) {
    if (!permitted(db,job)) throw FeedError("calendar_hold");
}


namespace {
bool checked_receipt(const Result& rows,std::size_t i,const string& day,const string& state,Book& prior,bool latest) {
    auto old=rows.maybe(i,"old"),newer=rows.maybe(i,"newer");
    if (old && *old!="manual" && *old!="complete")return false;
    Book original;
    Json existing=nullptr;
    if (old) {
        const auto n=rows.maybe(i,"n"),s=rows.maybe(i,"s");
        if (rows.maybe(i,"old_body")) {
            existing=rows.json(i,"old_body");
            if (!n || !s || !receipt_ok(original,existing,day,*old,*n,*s) ||
                !legacy_chain(original,existing,day))return false;
        } else if (*old!="manual" || n || s)return false;
    }
    if (!newer) return old && *old==state;
    const bool failed=*newer=="failed";
    if (failed && latest)return false;
    // A verified partial correction of a terminal manual decision remains
    // manual. It does not make the old day successful or eligible for retry.
    if (*newer=="partial") {
        if (state!="manual" || old!="manual" || existing.is_null())return false;
    } else if (!failed && (*newer!="complete" || state!="complete"))return false;
    if (!rows.maybe(i,"revised")) return false;
    const auto corrected=rows.json(i,"revised");
    Book current;
    if (!corrected.is_object() || corrected.at("verified")!=(!failed) ||
        corrected.at("state")!=*newer || corrected.at("trade_date")!=day ||
        !cal::digest(rows.get(i,"evidence_hash")) || !cal::digest(rows.get(i,"request_hash")) ||
        corrected.at("fingerprint")!=rows.get(i,"evidence_hash") ||
        corrected.at("batch_id")!=rows.get(i,"batch_id") ||
        corrected.at("revision").dump()!=rows.get(i,"revision") ||
        corrected.at("price_saved").dump()!=rows.get(i,"price_saved") || !corrected.contains("zero_codes") ||
        !receipt_ok(current,corrected,day,*newer,rows.get(i,"expected"),rows.get(i,"saved")))return false;
    if (failed) {
        // A failed intermediate attempt wrote no records. Only its explicit
        // protected set can carry the earlier obligations to a later success.
        if (!extend(current.saved,corrected.at("protected_codes")) ||
            current.saved!=(prior.expected.empty()?original.saved:prior.saved))return false;
        current.prices=prior.expected.empty()?original.prices:prior.prices;
    }
    if (!retains(current,original) || !retains(current,prior))return false;
    prior=std::move(current);
    const auto& link=corrected.at("legacy");
    if (!link.is_object())return false;
    if (!old)return link.empty();
    if (link.at("state")!=*old)return false;
    if (existing.is_null())return !link.contains("receipt_hash") && !link.contains("saved") && !link.contains("expected");
    return link.at("receipt_hash")==sha256(existing.dump()) && link.at("expected")==existing.at("expected") &&
           link.at("saved")==existing.at("saved") &&
           (!link.contains("missing_codes") || link.at("missing_codes")==existing.at("missing_codes")) &&
           (!link.contains("pending_info_codes") ||
             link.at("pending_info_codes")==existing.value("pending_info_codes",Json::array()));
}
} // namespace
namespace {
// The old dispatcher chose the earliest due, unrecorded exchange day. Its
// activation stamp, unlike a job log or the latest receipt, also accounts
// for an earlier day with no surviving row in either ledger.
bool origin_scope(Connection& db) {
    // Fail before mentioning a missing table or reading a column for which
    // this installation has no approval. No grants to legacy logins, table
    // owners or archive command-line clients are needed.
    auto scope=db.exec(R"(
      WITH allowed(rel,cols) AS (VALUES
        ('archive_activation',ARRAY['singleton','activated_at']::text[]),
        ('archive_daily',ARRAY['trade_date','state','expected','saved','receipt','updated_at','due_at']::text[])
      ), known AS (
        SELECT c.oid,c.relowner,c.relname,x.cols FROM allowed x JOIN pg_class c
          ON c.relnamespace='public'::regnamespace AND c.relname=x.rel
          AND c.relkind='r' AND c.relpersistence='p' AND NOT c.relrowsecurity AND NOT c.relispartition
          AND NOT pg_has_role(c.relowner,'MEMBER')
          AND NOT has_table_privilege(c.oid,'SELECT,DELETE,TRUNCATE,TRIGGER')
          AND NOT has_any_column_privilege(c.oid,'INSERT,UPDATE,REFERENCES')
          AND to_regclass(x.rel)=c.oid
          AND NOT EXISTS (SELECT FROM pg_rewrite WHERE ev_class=c.oid)
          AND NOT EXISTS (SELECT FROM pg_inherits WHERE inhparent=c.oid OR inhrelid=c.oid)
          AND EXISTS (SELECT FROM pg_constraint p JOIN pg_attribute a ON a.attrelid=c.oid
               AND a.attname=x.cols[1] WHERE p.conrelid=c.oid AND p.contype='p'
               AND p.conkey=ARRAY[a.attnum] AND p.convalidated)
      )
      SELECT count(*)=2 AND has_function_privilege(
        'pg_catalog.pg_try_advisory_xact_lock_shared(integer,integer)','EXECUTE') AND bool_and(
        NOT EXISTS(SELECT FROM unnest(k.cols) col LEFT JOIN pg_attribute a ON a.attrelid=k.oid
             AND a.attnum>0 AND NOT a.attisdropped AND a.attname=col
          WHERE a.attnum IS NULL OR (col='singleton' AND a.atttypid<>'bool'::regtype)
             OR (col IN ('activated_at','due_at') AND a.atttypid<>'timestamptz'::regtype)
             OR (col IN ('activated_at','due_at','singleton') AND
                (NOT a.attnotnull OR a.attgenerated<>'' OR NOT EXISTS (
                    SELECT FROM aclexplode(a.attacl) g WHERE g.grantee=current_user::regrole
                      AND g.grantor=k.relowner AND g.privilege_type='SELECT' AND NOT g.is_grantable))))
        AND NOT EXISTS(SELECT FROM pg_attribute a WHERE a.attrelid=k.oid AND a.attnum>0 AND NOT a.attisdropped
          AND (has_column_privilege(k.oid,a.attnum,'SELECT') IS DISTINCT FROM (a.attname::text=ANY(k.cols))
            OR has_column_privilege(k.oid,a.attnum,'SELECT WITH GRANT OPTION')
            OR has_column_privilege('public',k.oid,a.attnum,'SELECT')))
      ) ok FROM known k
    )");
    return scope.size()==1 && scope.maybe(0,"ok")=="t";
}

} // namespace
// The activation gate, day list, and all receipts share one statement
// snapshot. Re-run only at takeover boundaries and startup, never per tick.
bool recorded_prior_ok(Connection& db,const string& day,PriorEvidence* evidence,Second stopped) {
    auto fail=[&](const string& reason) {
        if (evidence) *evidence={reason,{}};
        return false;
    };
    if (!origin_scope(db)) return fail("prior_origin_scope");
    auto r=db.exec(R"(
        WITH activation AS MATERIALIZED (
            SELECT count(*)=1 AND bool_and(singleton AND isfinite(activated_at)) AS known,
                   min(activated_at) AS started
              FROM (SELECT singleton,activated_at FROM public.archive_activation LIMIT 2) a
        ), anchor AS (
            SELECT coalesce(c.cutover_day,$1::date) AS ref,c.previous_day,c.previous_state,
                   c.singleton IS TRUE AS registered, a.*,
                   least(c.stopped_at,to_timestamp(nullif($2::bigint,0)),statement_timestamp()) AS cutoff
              FROM activation a LEFT JOIN public.jkc_ingest_cutover c ON c.singleton
        ), prior AS MATERIALIZED (
            SELECT p.*,(SELECT max(t.trade_date) FROM public.trade_calendar t
                      WHERE t.trade_date BETWEEN p.ref-30 AND p.ref-1 AND t.is_trading) AS previous,
                    (SELECT max(t.trade_date) FROM public.trade_calendar t
                      WHERE t.trade_date BETWEEN p.ref-60 AND p.ref-31 AND t.is_trading) AS before_window
              FROM anchor p
        ), observed AS MATERIALIZED (
            SELECT b.d,t.is_trading AS opened,l.trade_date IS NOT NULL AS old,l.due_at,l.state,
                   (b.d+1+time '08:30') AT TIME ZONE 'Asia/Shanghai' AS due,
                   EXISTS(SELECT FROM public.jkc_archive_revision v WHERE v.trade_date=b.d) AS newer
              FROM prior p CROSS JOIN generate_series(1,30) g(i)
              CROSS JOIN LATERAL (SELECT (p.ref-g.i)::date d) b
              LEFT JOIN public.trade_calendar t ON t.trade_date=b.d
              LEFT JOIN public.archive_daily l ON l.trade_date=b.d
        ), origin AS MATERIALIZED (
            SELECT a.*,
              CASE
                WHEN a.known IS NOT TRUE OR a.started IS NULL OR a.started>a.cutoff THEN 'prior_activation_unknown'
                WHEN (SELECT count(*) FROM observed)<>30 OR a.previous IS NULL OR
                     EXISTS(SELECT FROM observed WHERE opened IS NULL OR d<date '2026-01-01') THEN 'prior_calendar_gap'
                WHEN a.started<((a.ref-30+time '08:30') AT TIME ZONE 'Asia/Shanghai')
                    AND (a.before_window IS NULL OR
                         a.started<((a.before_window+1+time '08:30') AT TIME ZONE 'Asia/Shanghai'))
                  THEN 'prior_history_uncovered'
                WHEN EXISTS(SELECT FROM observed WHERE opened AND due>a.cutoff) THEN 'prior_not_due'
                -- A second repair may already be running without a committed
                -- revision. Do not wait for it, or take a lock during review.
                WHEN EXISTS(SELECT FROM pg_locks l WHERE l.locktype='advisory' AND l.granted
                    AND l.database=(SELECT oid FROM pg_database WHERE datname=current_database())
                    AND l.classid=1246446371 AND l.objsubid=2 AND l.mode='ExclusiveLock'
                    AND l.objid BETWEEN ((a.ref-date '2000-01-01')-30)::oid
                        AND ((a.ref-date '2000-01-01')-a.registered::int)::oid) THEN 'prior_writer_busy'
                WHEN EXISTS(SELECT FROM observed WHERE opened AND due>a.started AND NOT old AND NOT newer)
                  THEN 'prior_both_missing'
                WHEN EXISTS(SELECT FROM observed WHERE opened AND due>a.started AND NOT old)
                  THEN 'prior_missing_dispatch'
                WHEN EXISTS(SELECT FROM observed WHERE old AND
                      (due_at IS DISTINCT FROM due OR due<=a.started OR due>a.cutoff OR NOT opened))
                  THEN 'prior_dispatch_mismatch'
                ELSE '' END AS fault,
              CASE WHEN a.started<((a.ref-30+time '08:30') AT TIME ZONE 'Asia/Shanghai')
                   THEN a.before_window END AS boundary_day
              FROM prior a
        ), keys AS (
            SELECT previous AS d FROM origin
            UNION SELECT d FROM observed WHERE old OR newer
        ), ledger AS MATERIALIZED (
            SELECT k.d,p.*,t.is_trading,a.state AS old,a.expected AS n,a.saved AS s,a.receipt AS old_body,
                   v.state AS newer,v.revision,v.batch_id,v.request_hash,v.evidence_hash,v.expected,v.price_saved,v.saved,
                   v.receipt AS revised,
                   coalesce(octet_length(a.receipt::text),0)::bigint+coalesce(octet_length(v.receipt::text),0) bytes
              FROM keys k CROSS JOIN origin p LEFT JOIN public.trade_calendar t ON t.trade_date=k.d
              LEFT JOIN public.archive_daily a ON a.trade_date=k.d
              LEFT JOIN LATERAL (SELECT state,revision,batch_id,request_hash,evidence_hash,expected,price_saved,saved,receipt
                  FROM public.jkc_archive_revision r WHERE r.trade_date=k.d ORDER BY revision LIMIT 17) v ON true
        ), data AS (
            SELECT ledger.*,sum(bytes) OVER ()<=8388608 AND count(*) OVER ()<=120 AS bounded
              FROM ledger
        )
        SELECT fault,boundary_day,extract(epoch FROM started) AS origin_time,d,ref,previous,previous_day,previous_state,is_trading,old,n,s,newer,revision,
               batch_id,request_hash,evidence_hash,expected,price_saved,saved,bounded,
               CASE WHEN bounded THEN old_body END AS old_body,CASE WHEN bounded THEN revised END AS revised,
               (registered OR (NOT EXISTS(SELECT FROM public.archive_daily WHERE trade_date>=ref)
                 AND NOT EXISTS(SELECT FROM public.jkc_archive_revision WHERE trade_date>=ref))) AS boundary
          FROM data ORDER BY d,revision
    )",{day,std::to_string(stopped)});
    if (!r.empty() && !r.get(0,"fault").empty()) return fail(r.get(0,"fault"));
    if (r.empty() || r.size()>120 || !r.maybe(0,"previous") || r.get(0,"bounded")!="t" ||
        r.get(0,"boundary")!="t")return fail("prior_receipt");
    if (auto ref=r.get(0,"ref");ref!=day && !attest(db,ref).ok())return fail("prior_calendar_gap");
    // The lower edge of a 30-day interval might fall on a weekend or
    // holiday. Require a trusted preceding session when using that fact.
    if (auto previous=r.maybe(0,"boundary_day");previous && !attest(db,*previous).ok())
        return fail("prior_calendar_gap");
    if (evidence) *evidence={"prior_receipt",{}};
    string witness;
    try {
        const auto previous=r.get(0,"previous");
        Book carry;
        int revision=0;
        for (std::size_t i=0;i<r.size();++i) {
            if (r.maybe(i,"is_trading")!="t")return false;
            const auto d=r.get(i,"d");
            const auto old=r.maybe(i,"old"),newer=r.maybe(i,"newer");
            if (newer && (++revision>16 || r.get(i,"revision")!=std::to_string(revision)))return false;
            const bool latest=i+1==r.size() || d!=r.get(i+1,"d");
            auto terminal=newer.value_or(old.value_or(""));
            if (terminal=="partial" && old=="manual")terminal="manual";
            if (!checked_receipt(r,i,d,terminal,carry,latest))return false;
            if (evidence && stopped) {
                // The value never leaves this transaction or enters the log.
                // Include both receipt bodies, even for a valid same-size correction.
                for (auto key:{"origin_time","d","old","n","s","old_body","newer","revision","batch_id",
                               "request_hash","evidence_hash","expected","price_saved","saved","revised"}) {
                    auto value=r.maybe(i,key);
                    witness+=value?sha256(*value):"-";
                    witness+='|';
                }
            }
            if (!latest)continue;
            revision=0;
            carry=Book{};
            if (d==previous && r.maybe(i,"previous_day") &&
               (r.get(i,"previous_day")!=previous || r.maybe(i,"previous_state")!=terminal))return false;
        }
    } catch(const std::exception&) {return false;}
    if (evidence) *evidence={{},stopped?sha256(witness):string()};
    return true;
}
} // namespace jkc::ingest
