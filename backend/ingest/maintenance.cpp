#ifdef JKC_CALENDAR_MODULE_ENABLED
#include "certified.hpp"
#endif
#include "jkc/ingest/worker.hpp"
#ifdef JKC_CALENDAR_MODULE_ENABLED
#include "calendar_host.hpp"
#endif
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace jkc::ingest {
namespace {
using std::string;
using View=std::string_view;
Json calendar(Connection& db,const string& day) {
    auto result=db.exec(R"(
        WITH dates AS (
            SELECT $1::date AS day,
                (date_trunc('year',$1::date::timestamp)+interval '1 year')::date ny
        )
        SELECT (SELECT is_trading FROM trade_calendar WHERE trade_date=t.day) AS trading,
            10-(SELECT count(*) FROM trade_calendar WHERE trade_date BETWEEN day-8 AND day+1) AS missing,
            (SELECT count(*) FROM trade_calendar WHERE trade_date>=ny AND trade_date<ny+interval '1 year') AS days,
            (SELECT count(*) FROM trade_calendar WHERE trade_date>=ny AND trade_date<ny+interval '1 year'
                 AND is_trading) AS open,
            (ny+interval '1 year')::date-ny AS year_days,
            EXISTS(SELECT FROM pg_inherits i JOIN pg_class c ON c.oid=i.inhrelid
              WHERE inhparent='asset_daily'::regclass AND (pg_get_expr(c.relpartbound,c.oid)='DEFAULT' OR
                c.relname='asset_daily_'||to_char(day,'YYYYMM'))) AS covered
        FROM dates t
    )",{day});
    auto today=result.maybe(0,"trading");
    int count=std::stoi(result.get(0,"days")),opened=std::stoi(result.get(0,"open"));
    Json status={{"trading",today?Json(*today=="t"):Json(nullptr)},
            {"calendar_missing",std::stoi(result.get(0,"missing"))},{"next_year_days",count},
            {"next_year_open",opened},{"next_year_ok",result.get(0,"days")==result.get(0,"year_days") && opened>=200 && opened<=260},
            {"partition_ok",result.get(0,"covered")=="t"}};
#ifdef JKC_CALENDAR_MODULE_ENABLED
    auto proof=attest(db,day,true);
    status["calendar_certified"]=proof.ok();
    status["calendar_issue"]=proof.fault;
    status["upcoming_calendar"]=proof.upcoming;
    if (!proof.ok())status["trading"]=nullptr;
    if (!proof.upcoming.empty())status["next_year_ok"]=proof.upcoming=="verified";
    status.update(month_coverage(db,day));
#endif
    return status;
}
Json slow_file(Second now) {
    // Read the existing aggregate only. Never open raw database logs.
    int fd=open("/var/log/jkc/slowq-summary.txt",O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
    if (fd<0) return {{"slow_ok",false},{"slow_state","missing"}};
    struct stat info{};
    char bytes[513];
    auto n=::fstat(fd,&info)==0 && S_ISREG(info.st_mode) && info.st_size<=512?::read(fd,bytes,sizeof(bytes)):-1;
    ::close(fd);
    if (n<=0 || n>512 || n!=info.st_size) return {{"slow_ok",false},{"slow_state","invalid"}};
    try {return parse_slow_summary(View(bytes,n),now);}
    catch(const std::exception&) {return {{"slow_ok",false},{"slow_state","invalid"}};}
}
}
Json parse_slow_summary(View input,Second now) {
    if (input.empty() || input.size()>512) throw FeedError("invalid_summary");
    while (!input.empty() && (input.back()=='\n' || input.back()=='\r')) input.remove_suffix(1);
    auto fields=split(input,'\t');
    if (fields.size()<5 || fields.size()>6) throw FeedError("invalid_summary");
    string stamp(fields.front());
    if (stamp.size()==19) stamp+="+08:00";
    if (stamp.size()>10 && stamp[10]==' ') stamp[10]='T';
    auto age=now-parse_time(stamp);
    auto integer=[&](int i) {
        if (fields[i].empty() || fields[i].size()>9 || fields[i].find_first_not_of("0123456789")!=View::npos)
            throw FeedError("invalid_summary");
        return std::stoi(string(fields[i]));
    };
    auto total=integer(1),over=integer(2),heavy=integer(3);
    auto max=decimal(fields[4]);
    if (!max || *max<0 || *max>1e10 || total<over || over<heavy) throw FeedError("invalid_summary");
    return {{"slow_ok",age>=0 && age<=30*3600 && over<=200 && *max<30000},
            {"age_s",age},{"max_ms",*max},{"over_1s",over},{"over_5s",heavy},{"over_500ms",total},
            {"ignored",fields.size()==6?integer(5):0}};
}
Outcome run_maintenance(Context& ctx,const Job& j) {
    Json receipt=Json::object();
    bool synchronized=true;
#ifdef JKC_CALENDAR_MODULE_ENABLED
    synchronized=check_exchange_calendar(ctx,j,receipt);
#endif
    Json result;
    {
        auto db=ctx.pool.acquire();
        result=calendar(db,j.day);
    }
#ifdef JKC_CALENDAR_MODULE_ENABLED
    synchronized=synchronized && result.at("calendar_certified")==true;
    if (synchronized)maintain_months(ctx,j,result);
#endif
    result.update(receipt);
    bool ok=synchronized && result.at("calendar_missing")==0 && result.at("partition_ok")==true &&
        (j.day.substr(5,2)!="12" || result.at("next_year_ok")==true);
    auto enabled=std::getenv("JKC_SLOW_SUMMARY");
    if (enabled && View(enabled)=="1") {
        result.update(slow_file(ctx.now()));
        ok=ok && result.at("slow_ok")==true;
    } else result["slow_state"]="disabled";
    return {ok?"complete":"partial",std::move(result),!ok};
}
Json read_plan(Pool& pool,const string& day) {
    if (!iso_day(day)) throw FeedError("invalid_day");
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION READ ONLY");
    auto record=calendar(db,day);
    std::optional<bool> trading;
    if (record.at("trading").is_boolean()) trading=record.at("trading").get<bool>();
    Json rows=Json::array();
    if (record.value("calendar_certified",true))
      for (auto& j:plan_day(day,trading)) rows.push_back({{"kind",j.kind},{"slot",j.slot},
         {"due_at",iso_time(j.due)},{"deadline",iso_time(j.deadline)},{"budget",j.budget}});
    tx.commit();
    return {{"day",day},{"calendar",record},{"planned",std::move(rows)}};
}
Json worker_status(Pool& pool,const string& day) {
    if (!iso_day(day)) throw FeedError("invalid_day");
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION READ ONLY");
    auto result=calendar(db,day);
    auto jobs=db.exec(R"(
        SELECT kind,state,count(*) n,sum(attempt) attempts FROM jkc_ingest_job WHERE day=$1
        GROUP BY kind,state ORDER BY kind,state
    )",{day});
    Json summary=Json::array();
    for (std::size_t i=0;i<jobs.size();++i) summary.push_back({{"kind",jobs.get(i,"kind")},
            {"state",jobs.get(i,"state")},{"count",std::stoi(jobs.get(i,"n"))},
            {"attempts",std::stoi(jobs.get(i,"attempts"))}});
    auto issues=db.exec("SELECT count(*) n FROM jkc_ingest_issue WHERE day=$1 AND resolved_at IS NULL",{day});
    tx.commit();
    return {{"day",day},{"calendar",std::move(result)},{"jobs",std::move(summary)},
            {"unresolved",std::stol(issues.get(0,"n"))}};
}
} // namespace jkc::ingest
