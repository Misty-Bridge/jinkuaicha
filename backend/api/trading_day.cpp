#include "market.hpp"
#include "../calendar/calendar_reader.hpp"
#include <cstdlib>

namespace jkc::api {
namespace {
void known(bool valid) {
    if (!valid) throw Error(503,"交易日历未就绪");
}
bool require_registration() {
    const auto* setting=std::getenv("JKC_MARKET_REQUIRE_CALENDAR");
    if (!setting || std::string_view(setting)=="0") return false;
    if (std::string_view(setting)=="1") return true;
    throw std::invalid_argument("invalid calendar policy");
}

// The market role may read the three public attestation columns, never the
// two original documents, probe history or write authority. Recompute both
// source maps' shared digest and the version from the canonical manifest.
void check_years(Connection& db,int first,int last,calendar::Millis now) {
    known(first>=2026 && first<=last && last<=2100 && last-first<=1);
    auto records=db.exec(R"SQL(
        SELECT r.trade_year,r.version,r.manifest,
               NOT has_any_column_privilege('public.jkc_calendar_release','INSERT,UPDATE') AND
               NOT has_table_privilege('public.jkc_calendar_release','DELETE,TRUNCATE,TRIGGER') AND
               NOT has_any_column_privilege('public.trade_calendar','INSERT,UPDATE') AND
               NOT has_table_privilege('public.trade_calendar','DELETE,TRUNCATE,TRIGGER') AS scoped,
               (SELECT jsonb_object_agg(c.trade_date::text,c.is_trading)
                FROM public.trade_calendar c
                WHERE c.trade_date>=make_date(r.trade_year,1,1)
                  AND c.trade_date<make_date(r.trade_year+1,1,1))=r.manifest->'days' AS matches
        FROM public.jkc_calendar_release r
        WHERE r.trade_year BETWEEN $1::int AND $2::int ORDER BY r.trade_year
    )SQL",{std::to_string(first),std::to_string(last)});
    known(records.size()==static_cast<std::size_t>(last-first+1));
    for (std::size_t i=0;i<records.size();++i) {
        const auto year=first+static_cast<int>(i);
        known(records.get(i,"trade_year")==std::to_string(year) && records.get(i,"scoped")=="t" &&
              records.get(i,"matches")=="t");
        (void)calendar::verify(records.json(i,"manifest"),year,records.get(i,"version"),now);
    }
}
} // namespace

void validate_calendar_policy() { (void)require_registration(); }

// A previous price is current only if the interval through today's session
// is known. Missing dates must never be interpreted as exchange closures.
// Use the caller's repeatable-read transaction for calendar, prices and NAV.
std::string market_day(Connection& db,const std::string& expected_today) {
    try {
        known(db.in_transaction());
        auto state=db.exec(R"SQL(
            WITH prior AS (
                SELECT max(trade_date) AS day FROM public.trade_calendar
                WHERE is_trading AND trade_date<current_date
            )
            SELECT current_date AS today,p.day AS prior,
                   CASE WHEN c.is_trading AND localtime>=time '09:30' THEN current_date
                        ELSE p.day END AS basis,
                   (SELECT count(is_trading) FROM public.trade_calendar
                    WHERE trade_date BETWEEN p.day AND current_date)=current_date-p.day+1 AS complete,
                   (extract(epoch FROM current_timestamp)*1000)::bigint AS now_ms,
                   to_regclass('public.jkc_calendar_release') IS NOT NULL AS registered
            FROM prior p JOIN public.trade_calendar c ON c.trade_date=current_date
        )SQL");
        known(state.size()==1 && state.maybe(0,"prior") && state.get(0,"complete")=="t");
        const auto today=state.get(0,"today");
        known(expected_today.empty() || today==expected_today);
        if (state.get(0,"registered")=="t") {
            check_years(db,std::stoi(state.get(0,"prior").substr(0,4)),
                        std::stoi(today.substr(0,4)),std::stoll(state.get(0,"now_ms")));
        } else known(!require_registration());
        return state.get(0,"basis");
    } catch (const std::exception&) {
        throw Error(503,"交易日历未就绪");
    }
}
} // namespace jkc::api
