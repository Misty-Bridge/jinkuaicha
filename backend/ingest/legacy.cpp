#include "jkc/ingest/legacy.hpp"
#include <string>

namespace jkc::ingest {
const std::string& legacy_predicate() {
    // No arbitrary row limit. The old scheduler also records the *end* of
    // work begun before handoff. Backdated INSERTs use the independent ID
    // boundary taken after the old side drained. Compare absolute instants.
    // Independent backup_pg and backup_check continue without role expansion.
    static const std::string signal=R"sql(CASE WHEN l.job_name IN ('backup_pg','backup_check') THEN false ELSE (
      l.job_name IN (
        'scan_codes','fetch_info','fetch_info_priority','fetch_holdings','fetch_nav',
        'fetch_realtime','fetch_kline','fetch_zero','close_zero_v1','nav_order_v2',
        'nav_order_floor_v2','est_nav','est_nav_slice','save_est_nav','daily_save',
        'daily_save_dispatch','archive_daily','check_partitions','check_calendar',
        'reload_calendar','calendar','slow_query','scan_codes_queued',
        'fetch_info_queued','fetch_holdings_queued','fetch_nav_queued',
        'fetch_realtime_queued','fetch_kline_queued','est_nav_confirmed',
        'est_nav_slice_confirmed','save_est_nav_confirmed','manual','manual_update',
        'sync_fund_universe','run_full_update','backfill_fund_info','backfill_premium_rate',
        'repair_nav_alignment','fix_money_market_funds','purge_non_exchange','reconcile_premium',
        'refresh_mv','mv_refresh','cache_clear','update_partitions','ensure_partitions',
        'load_calendar','sync_calendar','backup','job_backup','reload_trade_calendar',
        'ops/mv-refresh','ops/cache-clear','exec','/ops/mv-refresh','/ops/cache-clear','/exec'
      )
      OR split_part(l.job_name,'_',1) IN ('manual','job','fetch','calendar')
      OR (split_part(l.job_name,'_',1) IN
          ('scan','est','save','daily','archive','check','reload','slow','nav','close')
        AND (starts_with(l.job_name,'scan_codes_') OR starts_with(l.job_name,'est_nav_')
          OR starts_with(l.job_name,'save_est_nav_') OR starts_with(l.job_name,'daily_save_')
          OR starts_with(l.job_name,'archive_daily_') OR starts_with(l.job_name,'check_calendar_')
          OR starts_with(l.job_name,'check_partitions_') OR starts_with(l.job_name,'reload_calendar_')
          OR starts_with(l.job_name,'slow_query_') OR starts_with(l.job_name,'nav_order_')
          OR starts_with(l.job_name,'close_zero_'))))
    END)sql";
    // Scalar LIMIT is after the predicates. Request only the greatest
    // qualifying value, independently for event time and insertion ID.
    // EXISTS with correlated ORs can otherwise choose a pair of full scans.
    // The old archive ledger is written only by the retired stack. New
    // revisions go to a different table and are deliberately not blockers.
    static const std::string predicate=R"sql((
        c.legacy_log_id < 0
        OR c.legacy_log_id > COALESCE((SELECT max(id) FROM public.job_log),0)
        OR COALESCE((SELECT true FROM public.job_log l
                     WHERE GREATEST(l.started_at,l.finished_at)>=c.stopped_at AND
                     l.job_name NOT IN ('backup_pg','backup_check') AND )sql"+signal+R"sql(
                     ORDER BY GREATEST(l.started_at,l.finished_at) DESC LIMIT 1),false)
        OR COALESCE((SELECT true FROM public.job_log l
                     WHERE l.id>c.legacy_log_id AND )sql"+signal+R"sql(
                     ORDER BY l.id DESC LIMIT 1),false)
        OR EXISTS (SELECT FROM public.archive_daily a WHERE a.updated_at>=c.stopped_at)
    ))sql";
    return predicate;
}
bool legacy_blocked(Connection& db,std::int64_t stopped,std::int64_t watermark) {
    static const auto sql="SELECT "+legacy_predicate()+R"sql( AS blocked FROM (
        SELECT to_timestamp($1::bigint) AS stopped_at,$2::bigint AS legacy_log_id) c
    )sql";
    return db.exec(sql,{std::to_string(stopped),std::to_string(watermark)}).get(0,"blocked")!="f";
}
void registered_legacy_check(Connection& db) {
    static const auto sql="SELECT FROM public.jkc_ingest_cutover c WHERE "+legacy_predicate();
    if (!db.exec(sql).empty())throw LegacyActive();
}
} // namespace jkc::ingest
