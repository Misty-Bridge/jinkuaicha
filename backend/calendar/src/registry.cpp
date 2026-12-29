#include "registry.hpp"
#include <cstdlib>
#include <charconv>
#include <set>

namespace jkc::calendar {
namespace {
using std::string;
using View=std::string_view;
namespace fs=std::filesystem;
string hex(View bytes) {
    string out;out.reserve(bytes.size()*2);
    for (unsigned char c:bytes) {
        out+="0123456789abcdef"[c>>4];out+="0123456789abcdef"[c&15];
    }
    return out;
}
string decoded(const string& raw) {
    string out;
    require(raw.size()%2==0 && raw.size()<=1048576,"calendar_source_bytes");
    out.reserve(raw.size()/2);
    for (std::size_t i=0;i<raw.size();i+=2) {
        unsigned int value=0;
        auto r=std::from_chars(raw.data()+i,raw.data()+i+2,value,16);
        require(r.ec==std::errc{} && r.ptr==raw.data()+i+2,"calendar_source_bytes");
        out.push_back(char(value));
    }
    return out;
}
void require_writer(Connection& db) {
    auto r=db.exec(R"(
        SELECT current_setting('transaction_read_only')='off'
           AND NOT (r.rolsuper OR r.rolcreatedb OR r.rolcreaterole OR r.rolreplication OR r.rolbypassrls OR r.rolinherit)
           AND NOT pg_has_role(current_user,d.datdba,'MEMBER')
           AND NOT EXISTS(SELECT FROM pg_auth_members m WHERE m.member=r.oid)
           AND NOT has_schema_privilege(current_user,'public','CREATE')
           AND has_column_privilege('public.trade_calendar','trade_date','SELECT')
           AND has_column_privilege('public.trade_calendar','is_trading','SELECT')
           AND has_table_privilege('public.jkc_calendar_release','SELECT')
           AND has_table_privilege('public.jkc_calendar_release','INSERT')
           AND has_table_privilege('public.jkc_calendar_probe','SELECT')
           AND has_table_privilege('public.jkc_calendar_probe','INSERT')
           AND has_column_privilege('public.trade_calendar','trade_date','INSERT')
           AND has_column_privilege('public.trade_calendar','is_trading','INSERT')
           AND NOT EXISTS(SELECT FROM pg_class c WHERE c.relnamespace='public'::regnamespace
                 AND c.relkind IN ('r','p','m','v') AND (
                      pg_has_role(current_user,c.relowner,'MEMBER')
                      OR has_any_column_privilege(c.oid,'UPDATE')
                      OR has_table_privilege(c.oid,'DELETE,TRIGGER,TRUNCATE')
                      OR (c.relname NOT IN ('trade_calendar','jkc_calendar_release','jkc_calendar_probe')
                          AND has_any_column_privilege(c.oid,'INSERT'))))
           AS ok
          FROM pg_roles r JOIN pg_database d ON d.datname=current_database() WHERE r.rolname=current_user
    )");
    require(r.size()==1 && r.get(0,"ok")=="t","calendar_role");
}
void limits(Connection& db) {
    db.exec("SET LOCAL search_path=pg_catalog,public");
    auto limits=db.exec(R"(
        SELECT CASE WHEN s.setting::int=0 OR s.setting::int>cap.ms
                    THEN pg_catalog.set_config(s.name,cap.ms::text,true) ELSE s.setting END
        FROM pg_catalog.pg_settings s
        JOIN (VALUES ('statement_timeout',1700),('lock_timeout',150)) cap(name,ms)
          ON s.name=cap.name AND s.unit='ms'
    )");
    if (limits.size()!=2)throw DbError("08001");
}
Json compare(Connection& db,const Json& doc,Millis now) {
    int y=doc.at("year").get<int>();
    string d=ymd(local_day(now));
    bool revisions=db.exec("SELECT to_regclass('public.jkc_archive_revision') IS NOT NULL AS installed")
                      .get(0,"installed")=="t";
    const string extra=revisions?
        " OR EXISTS(SELECT FROM public.jkc_archive_revision r WHERE r.trade_date=c.day)":"";
    auto rows=db.exec(R"(
        WITH dates AS (SELECT k::date AS day,v::boolean AS scheduled FROM jsonb_each_text($1::jsonb) e(k,v))
        SELECT c.day,c.scheduled,t.is_trading,
               t.trade_date IS NOT NULL present,
               c.day < $2::date OR EXISTS(SELECT FROM public.archive_daily a WHERE a.trade_date=c.day)
    )"+extra+R"( AS protected
          FROM dates c LEFT JOIN public.trade_calendar t ON t.trade_date=c.day
        ORDER BY c.day
    )",{doc.at("days").dump(),d});
    require(rows.size()==doc.at("days").size(),"calendar_shape");
    Json preview=Json::array();
    int same=0,missing=0,protected_missing=0,conflicts=0;
    for (std::size_t i=0;i<rows.size();++i) {
        auto day=rows.get(i,"day");
        bool present=rows.get(i,"present")=="t";
        bool opened=rows.get(i,"scheduled")=="t";
        bool locked=rows.get(i,"protected")=="t";
        auto existing=rows.maybe(i,"is_trading");
        Json old=existing?Json(*existing=="t"):Json(nullptr);
        View status;
        if (!present) {
            if (locked) {++protected_missing;status="missing_protected";}
            else {++missing;status="missing";}
        } else if (old!=opened) {
            ++conflicts;status=locked?"conflict_protected":"conflict";
        } else {++same;status="same";}
        preview.push_back({{"day",day},{"scheduled",opened},{"existing",old},{"state",status}});
    }
    return {{"year",y},{"version",doc.at("version")},{"matched",same},{"missing",missing},
            {"missing_protected",protected_missing},{"conflicts",conflicts},
            {"ready",conflicts==0 && protected_missing==0 && missing==0},
            {"insertable",conflicts==0 && protected_missing==0},{"preview",std::move(preview)}};
}
void verify_bundle(const Bundle& b,Millis now) {
    const auto& doc=b.doc;
    int year=doc.at("year").get<int>();
    auto result=verify(doc,year,doc.at("version").get<string>(),now);
    require(reconcile(year,b.sh,b.sz,result.verified_ms)==doc,"calendar_provenance");
}
std::optional<Bundle> installed(Pool& pool,int year,Millis now) {
    auto db=pool.acquire();
    Transaction tx(db);
    db.exec("SET TRANSACTION READ ONLY");
    limits(db);
    auto r=db.exec(R"(
        SELECT manifest,version,encode(sse_body,'hex') sh,encode(szse_body,'hex') sz
          FROM public.jkc_calendar_release WHERE trade_year=$1
    )",{std::to_string(year)});
    tx.commit();
    if (r.empty())return {};
    auto doc=r.json(0,"manifest");
    verify(doc,year,r.get(0,"version"),now);
    auto raw=[&](bool sh){
        auto& s=doc.at("sources").at(sh?"sse":"szse");
        return Raw{s.at("url").get<string>(),decoded(r.get(0,sh?"sh":"sz")),s.at("fetched_ms").get<Millis>()};
    };
    return Bundle{doc,raw(true),raw(false)};
}
bool claim(Pool& pool,int year,Millis ms,const Guard& guard) {
    auto db=pool.acquire();
    Transaction tx(db);
    limits(db);require_writer(db);
    auto confirm=guard?guard(db):Verification{};
    require(!guard || bool(confirm),"calendar_actor");
    auto r=db.exec(R"(
        INSERT INTO public.jkc_calendar_probe(local_day,trade_year) VALUES($1,$2)
        ON CONFLICT DO NOTHING
    )",{ymd(local_day(ms)),std::to_string(year)});
    if (confirm) confirm();
    tx.commit();
    return r.affected()==1;
}
}
Bundle replay(const fs::path& root,const fs::path& evidence,int y,const string& pin,Millis now) {
    auto file=root/"calendar"/(std::to_string(y)+".json");
    auto doc=canonical(read_bytes(file,65536));
    verify(doc,y,pin,now);
    Bundle b{doc,captured(evidence,"sse-"+std::to_string(y)),captured(evidence,"szse-"+std::to_string(y))};
    verify_bundle(b,now);
    return b;
}
Json inspect(Pool& pool,const Bundle& src,Millis now,bool install,const Guard& guard) {
    verify_bundle(src,now);
    const auto& doc=src.doc;
    auto db=pool.acquire();
    Transaction tx(db);
    if (!install)db.exec("SET TRANSACTION READ ONLY");
    else db.exec("SET TRANSACTION ISOLATION LEVEL SERIALIZABLE");
    limits(db);
    auto year=std::to_string(doc.at("year").get<int>());
    if (install) {
        require_writer(db);
        require(db.exec("SELECT pg_try_advisory_xact_lock(1246446381,7300) AS locked").get(0,"locked")=="t",
                "calendar_busy");
    }
    auto confirm=install && guard?guard(db):Verification{};
    require(!install || !guard || bool(confirm),"calendar_actor");
    auto result=compare(db,doc,now);
    if (!install) {tx.commit();return result;}
    require(result.at("conflicts")==0,"calendar_conflict");
    require(result.at("missing_protected")==0,"calendar_protected");
    auto record=db.exec(R"(
        INSERT INTO public.jkc_calendar_release(trade_year,version,manifest,sse_body,szse_body)
        VALUES($1,$2,$3,decode($4,'hex'),decode($5,'hex')) ON CONFLICT(trade_year) DO NOTHING
    )",{year,doc.at("version").get<string>(),doc.dump(),hex(src.sh.body),hex(src.sz.body)});
    auto check=db.exec(R"(
        SELECT FROM public.jkc_calendar_release
         WHERE trade_year=$1 AND version=$2 AND manifest=$3::jsonb
           AND encode(sha256(sse_body),'hex')=$4 AND encode(sha256(szse_body),'hex')=$5
    )",{year,doc.at("version").get<string>(),doc.dump(),sha256(src.sh.body),sha256(src.sz.body)});
    require(check.size()==1,"calendar_pinned_version");
    auto inserted=db.exec(R"(
        INSERT INTO public.trade_calendar(trade_date,is_trading)
        SELECT k::date,v::boolean FROM jsonb_each_text($1::jsonb) e(k,v)
         WHERE k::date >= $2::date
           AND NOT EXISTS(SELECT FROM public.trade_calendar t WHERE t.trade_date=k::date)
        ORDER BY k ON CONFLICT(trade_date) DO NOTHING
    )",{doc.at("days").dump(),ymd(local_day(now))});
    auto done=compare(db,doc,now);
    require(done.at("ready")==true && result.at("missing")==inserted.affected(),"calendar_readback");
    require_writer(db);
    if (confirm) confirm();
    tx.commit();
    done["inserted"]=inserted.affected();
    done["registered"]=record.affected();
    return done;
}

namespace {
Json ensure(Pool& pool,const fs::path& root,int year,const Fetch& fetch,const Clock& now,const Guard& guard) {
    const auto when=now();
    auto prior=installed(pool,year,when);
    auto file=root/"calendar"/(std::to_string(year)+".json");
    if (!prior) {
        // A file with no matching database receipt isn't an authorization.
        // Unregistered files cannot authorize writes to the trading calendar.
        require(!fs::exists(fs::symlink_status(file)),"calendar_unapproved_file");
        require(claim(pool,year,when,guard),"calendar_already_checked");
        auto a=fetch(year,true);
        require(a.fetched_ms>=when && a.fetched_ms<=now(),"source_time");
        parse(year,true,a,year>=2028);
        // A year probe may finish its first request after a leadership
        // change. Recheck ownership and the lease before the second source,
        // then release both short transactions before doing any network I/O.
        if (guard) {
            auto db=pool.acquire();
            Transaction tx(db);
            limits(db);
            require_writer(db);
            auto verify=guard(db);
            require(bool(verify),"calendar_actor");
            verify();
            tx.commit();
        }
        require(local_day(now())==local_day(when),"source_time");
        auto b=fetch(year,false);
        auto t=now();
        require(b.fetched_ms>=a.fetched_ms && b.fetched_ms<=t && local_day(t)==local_day(when),"source_time");
        prior=Bundle{reconcile(year,a,b,t),std::move(a),std::move(b)};
    }
    if (fs::exists(fs::symlink_status(file)))
        require(read_bytes(file,65536)==prior->doc.dump()+"\n","immutable_conflict");
    auto result=inspect(pool,*prior,now(),true,guard);
    // If the process stops here, next startup recovers from the verified PG
    // record and originals. Nothing is overwritten and no new request is sent.
    publish(root,prior->doc);
    result.erase("preview");result["state"]="ready";
    return result;
}
}
Json cycle(Pool& pool,const fs::path& root,const Fetch& fetch,const Clock& now,const Guard& guard) {
    require(!root.empty() && root.is_absolute() && fs::is_directory(fs::symlink_status(root)),"calendar_root");
    auto t=now();
    auto y=local_year(t);
    bool warm=local_day(t)>=as_day(y,12);
    Json years=Json::array();
    int failures=0;
    bool stopped=false;
    for (int year=y;year<=y+int(warm);++year) {
        try {
            if (stopped && !installed(pool,year,now())) throw std::runtime_error("exchange_deferred");
            years.push_back(ensure(pool,root,year,fetch,now,guard));
        }catch(const DbError&) {
            ++failures;stopped=true;
            years.push_back({{"year",year},{"state","warning"},{"reason","calendar_database"}});
        }catch(const std::exception& e) {
            ++failures;
            View why=e.what();
            // Do not broaden requests after a malformed, incomplete or limited response.
            // An already registered year can still be verified locally.
            stopped=true;
            std::string reason="calendar_unverified";
            for (View known:{"calendar_conflict","calendar_protected","calendar_busy","calendar_pinned_version",
                  "calendar_role","calendar_actor","calendar_already_checked","calendar_disagreement","calendar_unapproved_file",
                  "weekend_disagreement","exchange_transport","exchange_content","exchange_deferred",
                  "immutable_conflict","notice_year","notice_identity","holiday_syntax","calendar_readback"})
                if (why==known) reason=known;
            if (why.starts_with("exchange_http_"))reason="exchange_http";
            years.push_back({{"year",year},{"state","warning"},{"reason",reason}});
        }
    }
    return {{"state",failures?"warning":"ready"},{"checked_at_ms",t},{"failures",failures},
            {"years",std::move(years)}};
}
Json configured_cycle(const Guard& guard) {
    const char* enabled=std::getenv("JKC_CALENDAR_SYNC_ENABLED");
    if (!enabled || View(enabled)!="1")return {{"state","disabled"}};
    const char* root=std::getenv("JKC_CALENDAR_ROOT");
    const char* conn=std::getenv("JKC_CALENDAR_DATABASE_URL");
    require(root && *root && conn && *conn,"calendar_unconfigured");
    Pool pool(conn,1);
    return cycle(pool,root,request,clock_ms,guard);
}
} // namespace jkc::calendar
