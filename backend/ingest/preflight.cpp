#ifdef JKC_CALENDAR_MODULE_ENABLED
#include "certified.hpp"
#endif
#include "jkc/ingest/trade.hpp"
#include "jkc/ingest/worker.hpp"
#include <algorithm>
#include <string>

namespace jkc::ingest {
namespace {
// All names are compiled in. Never inspect private relations or emit database
// identifiers, account names, connection settings, raw rows or query text.
// Planning only. Do not inspect raw plans, names, logs, or connection
// information outside this routine. An empty handoff table still has a plan.
Json legacy_access(Connection& db) {
    const auto blocks=db.exec(R"(
        SELECT (pg_relation_size('public.job_log') /
                current_setting('block_size')::bigint) AS heap_blocks
    )");
    auto plan=db.exec("EXPLAIN (FORMAT JSON, COSTS OFF) SELECT FROM public.jkc_ingest_cutover c WHERE "+
                      legacy_predicate()).json(0,"\"QUERY PLAN\"").at(0).at("Plan");
    int sequential=0,indexed=0;
    auto walk=[&](auto& self,const Json& node)->void {
        if (node.value("Relation Name","")=="job_log") {
            auto type=node.value("Node Type","");
            if (type=="Index Scan" || type=="Index Only Scan") ++indexed;
            else ++sequential;
        }
        if(node.contains("Plans"))for(const auto& child:node.at("Plans"))self(self,child);
    };
    walk(walk,plan);
    return {{"heap_blocks",std::stoll(blocks.get(0,"heap_blocks"))},
            {"ordered_scans",indexed},{"unbounded_scans",sequential},
            {"ordered",indexed>=3 && !sequential}};
}
struct Relation {
    const char* table;
    const char* key;
    const char* fields;
    const char* writable=nullptr; // null read-only, empty insert-only, otherwise UPDATE columns
};
constexpr Relation relations[]={
    {"fund_category","code category","", ""},
    {"fund_info","code","name fund_type market index_code redeem_days updated_at","name redeem_days updated_at"},
    {"fund_fee","code","purchase_fee_rate redemption_fee_rate purchase_limit purchase_status redeem_status fetched_at",
                      "purchase_fee_rate redemption_fee_rate purchase_limit purchase_status redeem_status fetched_at"},
    {"fund_daily","code trade_date","open high low close volume amount nav nav_date nav_type nav_source data_source float_share total_share premium_rate turnover_rate change_pct suspension_status fetch_batch_id created_at updated_at",
                    "open high low close volume amount nav nav_date nav_type nav_source data_source premium_rate suspension_status fetch_batch_id updated_at"},
    {"fund_holdings","code","quarter report_date holdings updated_at","quarter report_date holdings updated_at"},
    {"fund_asset_map","fund_code asset_code report_date","weight","weight"},
    {"asset_master","code","name asset_type market updated_at","name asset_type market updated_at"},
    {"asset_daily","code trade_date","close change_pct volume amount",""},
    {"fund_est_nav","code trade_date snapshot_time","est_nav est_change_pct holdings_contrib index_contrib coverage nav",""},
    {"trade_calendar","trade_date","is_trading"},
    {"archive_daily","trade_date","receipt state expected saved updated_at"},
    {"job_log","id","job_name started_at finished_at status detail"},
    {"jkc_archive_authority","singleton","first_day last_day"},
    {"jkc_archive_revision","trade_date revision","batch_id request_hash evidence_hash state expected price_saved saved receipt recorded_at",""},
    {"jkc_ingest_roster","day code category","first_seen",""},
    {"jkc_ingest_quote","day phase","batch_id generated_at quotes meta published_at","batch_id generated_at quotes meta published_at"},
    {"jkc_ingest_zero","day code","batch_id evidence verified_at",""},
    {"jkc_ingest_cutover","singleton","cutover_day packet_sha256 plan_sha256 legacy_sha256 stopped_at checked_at expires_at previous_day previous_state slots imported_at legacy_log_id",""},
    {"jkc_ingest_job","kind day slot","id due_at deadline budget state attempt lease_until result updated_at",
                    "due_at deadline budget state attempt lease_until result updated_at"},
    {"jkc_ingest_attempt","job_id attempt","started_at finished_at state result","finished_at state result"},
    {"jkc_ingest_issue","day kind code source","reason attempts updated_at resolved_at","reason attempts updated_at resolved_at"},
    {"jkc_ingest_addition","day code category","source",""},
    {"jkc_ingest_info","day code lane","position basic fee holdings attempts source_hash updated_at",
                    "basic fee holdings attempts source_hash updated_at"},
    {"jkc_ingest_listing","code","inception_date listed_on listing_source observed_at","inception_date listed_on listing_source observed_at"},
    {"jkc_ingest_recheck","day code reason","claimed_at detected_at","claimed_at detected_at"},
    {"jkc_ingest_observation","day code source sha256","market unit taken_at sample first_seen_at available_at source_version","available_at"},
    {"jkc_ingest_adjusted","code day as_of","close source sha256",""},
    {"jkc_ingest_pause","family","until_at observed_at","until_at observed_at"},
    {"jkc_ingest_probe","day","used","used"},
    {"jkc_ingest_fact","day kind code batch_id","id source source_version source_at zone observed_at available_at quality unit digest value prior_id","available_at"},
    {"jkc_ingest_nav_order","code nav_date","nav observed_at batch_id schedule_epoch purchase_status redeem_status nav_change_pct sha256",
                    "nav observed_at batch_id schedule_epoch purchase_status redeem_status nav_change_pct sha256"},
    {"jkc_ingest_original","day source sha256","captured_at source_version body retained_at",""},
    {"jkc_ingest_estimate","day","slot batch_id generated_at data meta","slot batch_id generated_at data meta"},
    {"jkc_ingest_est_slot","day bucket","generated_at batch_id nav_date count digest meta captured_at",""},
    {"jkc_ingest_adjusted_check","day code","batch_id captured_at sha256 changed",""},
};
Json required(bool archives) {
    Json rows=Json::array();
    for (const auto& r:relations) {
        rows.push_back({{"name",r.table},{"pk",r.key},{"fields",r.fields},
                        {"ins",r.writable!=nullptr && (archives || std::string_view(r.table)!="jkc_archive_revision")},{"upd",r.writable?r.writable:""}});
    }
    return rows;
}
Json inspect_schema(Connection& db,bool archives) {
    auto rows=db.exec(R"(
        WITH req AS (
           SELECT name,string_to_array(pk,' ') keys, string_to_array(pk,' ') || string_to_array(fields,' ') cols,
                 ins,string_to_array(upd,' ') upd
           FROM jsonb_to_recordset($1::jsonb) AS c(name text, pk text, fields text, ins bool, upd text)
        ), tables AS (
          SELECT r.*, c.oid,
               c.relkind IN ('p','r') AND c.oid=to_regclass(r.name) AND NOT c.relrowsecurity AS visible
            FROM req r LEFT JOIN pg_class c ON c.relnamespace='public'::regnamespace AND c.relname=r.name
        )
        SELECT name,oid IS NOT NULL AS present,visible,
             EXISTS(SELECT FROM pg_index i WHERE indrelid=t.oid AND indisunique AND indisvalid
                     AND indpred IS NULL AND indexprs IS NULL
                     AND indnkeyatts=cardinality(t.keys) AND indimmediate
                     AND (SELECT count(*) FROM pg_attribute a
                           WHERE a.attrelid=t.oid AND a.attname=ANY(t.keys)
                           AND a.attnum=ANY((i.indkey::int2[])[0:i.indnkeyatts-1]))=cardinality(t.keys)) key_ok,
             NOT EXISTS(SELECT FROM unnest(cols) col LEFT JOIN pg_attribute a ON a.attrelid=t.oid
                         AND a.attname=col AND a.attnum>0 AND NOT a.attisdropped
                         WHERE a.attnum IS NULL OR
                          (col IN ('nav','close','premium_rate','nav_change_pct','est_nav','volume') AND
                            a.atttypid NOT IN ('numeric'::regtype,'bigint'::regtype)) OR
                          (col IN ('trade_date','nav_date','report_date','day','as_of','listed_on')
                             AND a.atttypid<>'date'::regtype) OR
                          ((col IN ('meta','quotes','receipt','evidence','sample','result','value','data')
                             OR (col='holdings' AND t.name='fund_holdings')) AND a.atttypid<>'jsonb'::regtype) OR
                          (col IN ('snapshot_time','lease_until','due_at','observed_at','captured_at','available_at',
                                   'generated_at','first_seen_at','recorded_at','verified_at','published_at')
                             AND a.atttypid<>'timestamptz'::regtype)) columns_ok,
             (NOT ins OR has_table_privilege(t.oid,'INSERT'))
              AND (t.name<>'fund_asset_map' OR has_table_privilege(t.oid,'DELETE'))
              AND NOT EXISTS(SELECT FROM pg_attribute a WHERE a.attrelid=t.oid
                  AND a.attname=ANY(cols) AND (NOT has_column_privilege(t.oid,a.attnum,'SELECT')
                      OR (a.attname=ANY(upd) AND NOT has_column_privilege(t.oid,a.attnum,'UPDATE')))) access_ok
        FROM tables t ORDER BY name
    )",{required(archives).dump()});
    Json missing=Json::array(),incompatible=Json::array(),rights=Json::array();
    bool legacy=false,extension=false;
    for (std::size_t i=0;i<rows.size();++i) {
        auto name=rows.get(i,"name");
        if (rows.get(i,"present")!="t") {missing.push_back(name);continue;}
        if (name.starts_with("jkc_")) extension=true;
        else legacy=true;
        if (rows.maybe(i,"visible")!="t" || rows.get(i,"key_ok")!="t" || rows.get(i,"columns_ok")!="t")
            incompatible.push_back(name);
        if (rows.maybe(i,"access_ok")!="t") rights.push_back(name);
    }
    auto guard=db.exec(R"(
        SELECT current_setting('server_version_num')::int>=140000 AS pg14,
           to_regclass('public.jkc_archive_excerpt_release') IS NOT NULL AS release,
           current_setting('transaction_read_only')::bool AS readonly,
           current_setting('default_transaction_read_only')::bool OR pg_is_in_recovery() AS database_readonly,
           has_schema_privilege('public','CREATE') AS schema_create,
           has_database_privilege(current_database(),'TEMP') AS temp
    )");
    if (guard.get(0,"release")!="t") missing.push_back("jkc_archive_excerpt_release");
    bool ok=missing.empty() && incompatible.empty() && guard.get(0,"pg14")=="t";
    auto mode=!extension?legacy?"legacy_only":"unprovisioned":!missing.empty()?"incomplete":
         !ok?"incompatible":rights.empty()?"provisioned":"permissions";
    return {{"mode",mode},{"schema_ok",ok},{"missing",missing},{"incompatible",incompatible},
        {"missing_grants",rights},{"pg14_or_later",guard.get(0,"pg14")=="t"},
        {"schema_create",guard.get(0,"schema_create")=="t"},{"temp",guard.get(0,"temp")=="t"},
        {"archive_enabled",archives},{"database_read_only",guard.get(0,"database_readonly")=="t"},
        {"read_only",guard.get(0,"readonly")=="t"},{"can_start",false},{"market_ready",false}};
}
} // namespace

Json inspect_startup(Pool& pool,const std::string& day,bool archives) {
    if (!iso_day(day)) throw FeedError("invalid_day");
    Json out;
    {
        auto db=pool.acquire();
        Transaction tx(db);
        db.exec("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ, READ ONLY");
        limit_waits(db,4000,500);
        out=inspect_schema(db,archives);
        out["day"]=day;
        if (out.at("schema_ok")!=true || !out.at("missing_grants").empty()) return out;
        auto rows=db.exec(R"(
            WITH prior AS MATERIALIZED (
                SELECT trade_date FROM trade_calendar WHERE trade_date<$1 AND is_trading
                ORDER BY trade_date DESC LIMIT 5
            ), universe AS MATERIALIZED (
                SELECT DISTINCT code FROM fund_category WHERE category IN ('LOF','ETF')
            )
            SELECT (SELECT count(*) FROM prior) n,
                (SELECT max(trade_date) FROM prior) previous,
                (SELECT is_trading FROM trade_calendar WHERE trade_date=$1) trading,
                (SELECT count(*) FROM trade_calendar WHERE trade_date BETWEEN
                    least((SELECT min(trade_date) FROM prior),$1::date-8) AND $1::date+1)
                    = $1::date-least((SELECT min(trade_date) FROM prior),$1::date-8)+2 AS contiguous,
                (SELECT count(*) FROM fund_category WHERE category='ETF') etf,
                (SELECT count(*) FROM fund_category WHERE category='LOF') lof,
                EXISTS(SELECT FROM universe WHERE code !~ '^[15][0-9]{5}$') malformed,
                EXISTS(SELECT FROM universe u JOIN fund_daily d USING(code) JOIN prior USING(trade_date)
                       WHERE )"+dated_trade_sql+R"() baseline,
                EXISTS(SELECT FROM archive_daily WHERE trade_date BETWEEN $1::date-30 AND $1::date
                         AND state IN ('queued','running')) legacy_busy,
                has_any_column_privilege('public.jkc_archive_revision','INSERT') AS archive_acl,
                EXISTS(SELECT FROM jkc_archive_authority WHERE $1::date BETWEEN first_day AND last_day) authorized,
                EXISTS(SELECT FROM pg_locks WHERE locktype='advisory' AND granted
                    AND database=(SELECT oid FROM pg_database WHERE datname=current_database())
                    AND classid=1246446381 AND objid=3 AND objsubid=2) runner_active,
                EXISTS(SELECT FROM jkc_ingest_job WHERE state='running' AND lease_until>clock_timestamp()) worker_busy
        )",{day});
        auto yes=[&](auto key){return rows.get(0,key)=="t";};
        auto prev=rows.maybe(0,"previous");
        auto today=rows.maybe(0,"trading");
        bool ready=rows.get(0,"n")=="5" && yes("contiguous") && !yes("malformed") &&
              rows.get(0,"etf")!="0" && rows.get(0,"lof")!="0" && yes("baseline");
        out.update({{"previous_trade",prev?Json(*prev):Json(nullptr)},
            {"trading",today?Json(*today=="t"):Json(nullptr)},{"calendar_ok",yes("contiguous")},
            {"previous_count",std::stoi(rows.get(0,"n"))},{"baseline",yes("baseline")},
            {"etf",std::stoi(rows.get(0,"etf"))},{"lof",std::stoi(rows.get(0,"lof"))},
            {"invalid_codes",yes("malformed")},{"archive_authorized",yes("authorized")},{"archive_acl",yes("archive_acl")},
            {"legacy_busy",yes("legacy_busy")},{"worker_busy",yes("worker_busy")},{"runner_active",yes("runner_active")},
            {"market_ready",ready}});
#ifdef JKC_CALENDAR_MODULE_ENABLED
        auto proof=attest(db,day,true);
        bool registered=!db.exec("SELECT FROM public.jkc_ingest_cutover WHERE singleton").empty();
        if (!registered && day.ends_with("-12-31") && proof.upcoming=="calendar_unavailable")
            proof.fault="calendar_upcoming";
        out["calendar_certified"]=proof.ok();
        out["calendar_issue"]=proof.fault;
        out["upcoming_calendar"]=proof.upcoming;
        out.update(month_coverage(db,day));
        PriorEvidence prior;
        out["previous_archive_ok"]=recorded_prior_ok(db,day,&prior);
        out["previous_archive_issue"]=prior.issue;
        out["registered"]=registered;
        if(!proof.ok() || !out.at("partition_current_ok").get<bool>() ||
           !out.at("previous_archive_ok").get<bool>() ||
           (!out.at("registered").get<bool>() && out.at("partition_ok")!=true))out["market_ready"]=false;
#endif
        tx.commit();
    }
    if (out.at("database_read_only")==true) {out["mode"]="read_only_connection";return out;}
    try {
        validate_writer(pool,archives);
        auto db=pool.acquire();
        Transaction tx(db);
        db.exec("SET TRANSACTION ISOLATION LEVEL READ COMMITTED, READ ONLY");
        limit_waits(db,1500,150);
        out["legacy_guard"]=legacy_access(db);
        registered_legacy_check(db);
        tx.commit();
    }
    catch (const LegacyActive&) {out["mode"]="cutover_legacy_resumed";return out;}
    catch (const FeedError&) {out["mode"]="writer_scope";return out;}
    if (out.at("schema_create")==true) {out["mode"]="unsafe_schema";return out;}
    if (out.at("runner_active")==true) {out["mode"]="writer_running";return out;}
    if (out.at("legacy_busy")==true) {out["mode"]="legacy_busy";return out;}
    if (out.at("trading").is_null()) {out["mode"]="calendar_missing";return out;}
#ifdef JKC_CALENDAR_MODULE_ENABLED
    if (out.at("calendar_certified")!=true) {
        out["mode"]=out.at("calendar_issue");
        out["calendar_ok"]=false;
        out["trading"]=nullptr;
        out["previous_trade"]=nullptr;
        return out;
    }
    if (out.at("previous_archive_ok")!=true) {out["mode"]="cutover_archive_conflict";return out;}
    if (out.at("partition_current_ok")!=true) {out["mode"]="partition_current_missing";return out;}
    if (out.at("registered")!=true && out.at("partition_ok")!=true) {
        out["mode"]="partition_next_missing";return out;
    }
#endif
    // A provisioned empty roster may warm up through the ordinary scan,
    // info and K-line jobs. Publication still requires an active cohort.
    out["mode"]=out.at("market_ready")==true ? "ready":"warming";
    out["can_start"]=true;
    return out;
}
} // namespace jkc::ingest
