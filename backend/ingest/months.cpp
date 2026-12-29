#include "certified.hpp"
#include "calendar_host.hpp"
#include <cstdlib>

namespace jkc::ingest {
using std::string;
// Only catalog metadata. A name alone cannot prove partition routing.
Json month_coverage(Connection& db,const string& day) {
    auto rows=db.exec(R"(
        WITH p AS MATERIALIZED (
           SELECT c.oid, pt.partdefid<>0 AS has_default
             FROM pg_class c JOIN pg_partitioned_table pt ON pt.partrelid=c.oid
            WHERE c.oid=to_regclass('public.asset_daily') AND c.relkind='p' AND c.relpersistence='p'
              AND NOT c.relrowsecurity AND NOT c.relispartition
              AND pt.partstrat='r' AND pt.partnatts=1 AND pg_get_partkeydef(c.oid)='RANGE (trade_date)'
              AND EXISTS(SELECT FROM pg_attribute a WHERE a.attrelid=c.oid AND a.attname='trade_date'
                  AND a.atttypid='date'::regtype AND a.attnotnull AND NOT a.attisdropped)
        ), children AS MATERIALIZED (
           SELECT c.relname,pg_get_expr(c.relpartbound,c.oid) AS bound,
               c.relnamespace='public'::regnamespace AND c.relkind='r' AND c.relispartition
                 AND NOT i.inhdetachpending AND c.relpersistence='p' AND NOT c.relrowsecurity AS ordinary
             FROM p JOIN pg_inherits i ON i.inhparent=p.oid JOIN pg_class c ON c.oid=i.inhrelid
        ), months AS (
           SELECT 'asset_daily_'||to_char(x,'YYYYMM') AS name,
              format('FOR VALUES FROM (%L) TO (%L)',x::date,(x+interval '1 month')::date) AS wanted
             FROM generate_series(date_trunc('month',$1::date::timestamp),
                     date_trunc('month',$1::date::timestamp)+interval '1 month',interval '1 month') x
        )
        SELECT p.has_default, (SELECT count(*) FROM children) AS total,
              EXISTS(SELECT FROM children WHERE bound='DEFAULT' AND ordinary) AS fallback,
              EXISTS(SELECT FROM children WHERE bound=m.wanted AND ordinary AND relname=m.name) AS exact,
              EXISTS(SELECT FROM children WHERE bound=m.wanted) AS matched,
              to_regclass('public.'||m.name) IS NOT NULL AS named
          FROM p CROSS JOIN months m ORDER BY m.name
    )",{day});
    if (rows.size()!=2) return {{"partition_ok",false},{"partition_current_ok",false},
                                {"partition_state","parent_shape"},{"partition_missing",2}};
    bool def=rows.get(0,"has_default")=="t";
    bool fallback=def && rows.get(0,"total")=="1" && rows.get(0,"fallback")=="t";
    bool conflict=false;
    int missing=0;
    for (int i=0;i<2;++i) {
        if (rows.get(i,"exact")=="t")continue;
        ++missing;
        if (rows.get(i,"matched")=="t" || rows.get(i,"named")=="t") conflict=true;
    }
    bool ok=!conflict && (missing==0 || fallback);
    return {{"partition_ok",ok},{"partition_current_ok",ok || rows.get(0,"exact")=="t"},
       {"partition_state",conflict?"conflict":!missing?"months":fallback?"default_only":def?"default_mixed":"missing"},
       {"partition_missing",missing}};
}
namespace {
int attach_months(Context& ctx,const Job& j,const char* dsn) {
    if (!ctx.may_receive() || ctx.stopping())throw FeedError("partition_paused");
    Pool only(dsn,1);
    auto db=only.acquire();
    Transaction tx(db);
    db.exec("SET LOCAL search_path=pg_catalog,pg_temp");
    limit_waits(db,1700,150);
    auto verify=calendar_guard(ctx,j)(db);
    // The owner-only template is installed separately. No SQL name, range,
    // provisioner or credential comes from a job or from an API request.
    auto trusted=db.exec(R"(
        SELECT 1 FROM pg_proc p JOIN pg_namespace n ON n.oid=p.pronamespace
        JOIN pg_roles r ON r.oid=p.proowner JOIN pg_language l ON l.oid=p.prolang
        WHERE p.oid='jkc_asset_maintenance.ensure_months(date)'::regprocedure
         AND p.prokind='f' AND p.prosecdef AND p.prorettype='integer'::regtype AND l.lanname='plpgsql'
         AND p.proowner=n.nspowner AND p.proowner=(SELECT relowner FROM pg_class WHERE oid='public.asset_daily'::regclass)
         AND NOT (r.rolcanlogin OR r.rolsuper OR r.rolcreatedb OR r.rolcreaterole OR r.rolbypassrls OR r.rolreplication)
         AND p.proconfig @> ARRAY['search_path=pg_catalog, pg_temp','DateStyle=ISO, YMD','TimeZone=Asia/Shanghai']
         AND cardinality(p.proconfig)=3 AND has_function_privilege(p.oid,'EXECUTE')
         AND encode(sha256(convert_to(p.prosrc,'UTF8')),'hex')='b279998bf5239c4cbcbba645eb07fa0bb6773c1d12ba3ae854fcf219d5ebb084'
    )");
    if (trusted.size()!=1)throw FeedError("partition_role");
    auto added=db.exec("SELECT jkc_asset_maintenance.ensure_months($1::date) added",{j.day});
    auto created=std::stoi(added.get(0,"added"));
    if (created<0 || created>2 || month_coverage(db,j.day).at("partition_state")!="months")
        throw FeedError("partition_readback");
    verify();
    tx.commit();
    return created;
}
}
void maintain_months(Context& ctx,const Job& j,Json& status) {
    status["partition_created"]=0;
    if (status.at("partition_state")!="missing")return;
    auto enabled=std::getenv("JKC_PARTITION_SYNC_ENABLED");
    if (!enabled || std::string_view(enabled)!="1")return;
    auto conn=std::getenv("JKC_PARTITION_DATABASE_URL");
    if (!conn || !*conn) {status["partition_state"]="unconfigured";return;}
    try {
        auto n=attach_months(ctx,j,conn);
        auto db=ctx.pool.acquire(std::chrono::milliseconds{150});
        status.update(month_coverage(db,j.day));
        status["partition_created"]=n;
    } catch(const DbError& e) {
        status["partition_state"]=e.sqlstate()=="55P03"?"busy":"database";
        status["partition_ok"]=false;
    } catch(const std::exception&) {
        status["partition_state"]="guard";
        status["partition_ok"]=false;
    }
}
} // namespace jkc::ingest
