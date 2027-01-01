#include "late.hpp"
#include <openssl/sha.h>
#include <algorithm>
#include <set>

namespace jkc::late {
namespace {
using std::string;
void check(bool ok) { if (!ok) throw std::invalid_argument("late_amount_rejected"); }
string digest(const string& x) {
    unsigned char d[SHA256_DIGEST_LENGTH];
    SHA256(reinterpret_cast<const unsigned char*>(x.data()),x.size(),d);
    constexpr char hex[]="0123456789abcdef";
    string out;
    for (auto b:d) {out+=hex[b>>4]; out+=hex[b&15];}
    return out;
}
bool pin(const string& x) {
    return x.size()==64 && x!=string(64,'0') && x.find_first_not_of("0123456789abcdef")==string::npos;
}
void key(const string& d,const string& c) {
    check(d.size()==10 && d[4]=='-' && d[7]=='-' && d.find_first_not_of("0123456789-")==string::npos);
    check(c.size()==6 && c.front()=='1' && c.find_first_not_of("0123456789")==string::npos);
}
enum class Purpose { read, ingest, freeze };

// Check effective privileges, including table grants, inherited grants and PUBLIC.
// Reject dual-purpose identities, even for a retry returning an existing row.
void authorize(Connection& db,Purpose purpose) {
    const char* mode=purpose==Purpose::read?"read":purpose==Purpose::ingest?"ingest":"freeze";
    auto result=db.exec(R"(
      WITH scope AS (
        SELECT oid,relname,relowner,relrowsecurity FROM pg_class WHERE oid IN
        ('public.fund_daily'::regclass,'public.fund_info'::regclass,'public.trade_calendar'::regclass,
         'public.fund_category'::regclass,'public.archive_daily'::regclass,'public.jkc_archive_revision'::regclass,
         'public.jkc_late_amount'::regclass,'public.jkc_late_freeze'::regclass)
      ), policy AS (
        SELECT CASE WHEN $1 <> 'read' THEN $1
          WHEN has_any_column_privilege('public.jkc_late_amount','INSERT') THEN 'ingest'
          WHEN has_any_column_privilege('public.jkc_late_freeze','INSERT') THEN 'freeze'
          ELSE 'read' END AS purpose
      ), allowed AS (
        SELECT oid,attnum,
          CASE WHEN purpose='ingest' AND relname='jkc_late_amount'
                 THEN attname IN ('fingerprint','day','code','legacy_sha','daily_sha','raw_cny','first_received','proof')
               WHEN purpose='freeze' AND relname='jkc_late_freeze'
                 THEN attname IN ('run_key','day','code','deadline_ms','result')
               ELSE false END AS expected
        FROM scope JOIN pg_attribute ON attrelid=oid CROSS JOIN policy
        WHERE attnum>0 AND NOT attisdropped AND relname IN ('jkc_late_amount','jkc_late_freeze')
      )
      SELECT 1 FROM pg_roles r WHERE rolname=current_user AND current_user=session_user
        AND NOT (rolsuper OR rolbypassrls OR rolcreatedb OR rolcreaterole OR rolreplication)
        AND NOT EXISTS (SELECT FROM pg_auth_members m WHERE m.member=r.oid)
        AND NOT has_schema_privilege('public','CREATE')
        AND NOT has_database_privilege(current_database(),'CREATE')
        AND NOT has_column_privilege('public.jkc_late_amount','recorded','INSERT')
        AND NOT has_column_privilege('public.jkc_late_freeze','locked','INSERT')
        AND (SELECT count(*) FROM scope)=8
        AND NOT EXISTS (SELECT FROM scope c WHERE c.relrowsecurity OR c.relowner=r.oid
          OR has_table_privilege(c.oid,'INSERT,UPDATE,DELETE,TRUNCATE,TRIGGER,REFERENCES')
          OR has_any_column_privilege(c.oid,'UPDATE,REFERENCES')
          OR (c.relname NOT IN ('jkc_late_amount','jkc_late_freeze') AND has_any_column_privilege(c.oid,'INSERT'))
        )
        AND (SELECT count(*) FROM allowed WHERE expected)=CASE (SELECT purpose FROM policy) WHEN 'ingest' THEN 8 WHEN 'freeze' THEN 5 ELSE 0 END
        AND NOT EXISTS (SELECT FROM allowed a WHERE
             has_column_privilege(a.oid,a.attnum,'INSERT') IS DISTINCT FROM a.expected
             OR has_column_privilege('public',a.oid,a.attnum,'INSERT')
             OR has_column_privilege(a.oid,a.attnum,'INSERT WITH GRANT OPTION'))
    )",{mode});
    check(result.size()==1);
}
void start(Connection& db,Purpose purpose) {
    bool ro=purpose==Purpose::read;
    check(db.in_transaction());
    db.exec(ro?"SET TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY":"SET TRANSACTION ISOLATION LEVEL REPEATABLE READ");
    db.exec("SET LOCAL search_path=pg_catalog");
    db.exec("SET LOCAL timezone='Asia/Shanghai'");
    db.exec("SET LOCAL datestyle='ISO,YMD'");
    db.exec("SET LOCAL statement_timeout='1800ms'");
    db.exec("SET LOCAL lock_timeout='120ms'");
    db.exec("SET LOCAL jit=off");
    authorize(db,purpose);
}
Json base(Connection& db,const string& day,const string& code) {
    key(day,code);
    auto r=db.exec(R"(
    SELECT encode(sha256(convert_to(to_jsonb(a)::text,'UTF8')),'hex') AS legacy,
           encode(sha256(convert_to(to_jsonb(d)::text,'UTF8')),'hex') AS daily
    FROM public.archive_daily a
    JOIN public.fund_daily d USING(trade_date)
    JOIN public.trade_calendar t USING(trade_date)
    JOIN public.fund_info f ON f.code=d.code
    WHERE a.trade_date=$1::date AND d.code=$2 AND t.is_trading
      AND a.state='manual' AND a.attempts=3 AND a.expected>a.saved
      AND jsonb_array_length(a.receipt->'missing_codes')=a.expected-a.saved
      AND jsonb_array_length(a.receipt->'codes')=a.saved
      AND (SELECT count(*) FROM jsonb_array_elements_text(a.receipt->'missing_codes') x WHERE x=$2)=1
      AND NOT (a.receipt->'codes' ? $2)
      AND NOT EXISTS(SELECT FROM public.jkc_archive_revision z WHERE z.trade_date=d.trade_date)
      AND f.market='SZ' AND btrim(f.name)<>''
      AND (SELECT count(*)=1 AND bool_and(category='ETF') FROM public.fund_category
        WHERE code=d.code AND category IN ('ETF','LOF'))
      AND d.data_source='tencent_kline' AND d.amount IS NULL AND d.volume>0
      AND d.low>0 AND d.high>=d.low AND d.close BETWEEN d.low AND d.high AND d.open BETWEEN d.low AND d.high
      AND d.nav_date=d.trade_date AND d.nav_type='confirmed' AND d.nav>0 AND d.nav<'Infinity'::numeric
      AND d.suspension_status IN ('unknown','trading')
    )",{day,code});
    if(r.empty())return nullptr;
    check(r.size()==1);
    return {{"legacy_sha",r.get(0,"legacy")},{"daily_sha",r.get(0,"daily")}};
}
Json manifest(const Bundle& b) {
    key(b.day,b.code);key(b.day,b.control);
    check(b.code!=b.control && pin(b.legacy_sha)&&pin(b.daily_sha));
    Json j={{"version","late-sz-etf-1"},{"day",b.day},{"code",b.code},{"market","SZ"},{"board","ETF"},
       {"control",b.control},{"legacy_sha",b.legacy_sha},{"daily_sha",b.daily_sha},{"unit","CNY/lots"}};
    const char* names[]={"szse","control_szse","eastmoney","tencent_kline"};
    for(size_t i=0;i<4;++i){
        const auto& a=b.bodies[i];
        check(!a.raw.empty()&&a.raw.size()<=(i==3?1048576U:524288U)&&pin(a.collector_sha));
        check(a.received_ms>0&&a.received_ms<4102444800000LL);
        j["sources"][names[i]]={{"received_ms",a.received_ms},{"body_sha",digest(a.raw)},{"collector_sha",a.collector_sha}};
    }
    return j;
}
// Check duplicate keys before PG jsonb conversion; never use JSON floating point to write currency.
void strict(const string& bytes){
    std::vector<std::set<string>> keys;
    auto parsed=Json::parse(bytes,[&](int depth,auto event,auto& value){
        check(depth<24);
        if(event==Json::parse_event_t::object_start)keys.emplace_back();
        if(event==Json::parse_event_t::key)check(!keys.empty()&&keys.back().insert(value.template get<string>()).second);
        if(event==Json::parse_event_t::object_end)keys.pop_back();
        return true;
    });
    check(parsed.is_object());
}
Json view(Connection& db,const string& d,const string& c){
    auto b=base(db,d,c);
    Json v={{"day",d},{"code",c},{"archive_changed",false},{"basis","late_only"},{"amount",nullptr}};
    if(b.is_null()){v["status"]="ineligible";return v;}
    auto rows=db.exec(R"(
       SELECT fingerprint,raw_cny::text AS exact,raw_cny::numeric(16,2)::text AS rounded,
              first_received::text AS received, recorded::text AS recorded,proof::text AS proof,
              bool_and(raw_cny=(SELECT raw_cny FROM public.jkc_late_amount WHERE day=$1 AND code=$2
                      AND legacy_sha=$3 AND daily_sha=$4 ORDER BY recorded,fingerprint LIMIT 1)) OVER() AS agrees
       FROM public.jkc_late_amount WHERE day=$1 AND code=$2 AND legacy_sha=$3 AND daily_sha=$4
       ORDER BY recorded,fingerprint LIMIT 1)",{d,c,b["legacy_sha"].get<string>(),b["daily_sha"].get<string>()});
    if(rows.empty()){v["status"]="missing";return v;}
    if(rows.get(0,"agrees")!="t"){v["status"]="conflict";return v;}
    v["status"]="supplemental";
    v["amount"]=rows.get(0,"exact");v["rounded"]=rows.get(0,"rounded");
    v["recorded"]=rows.get(0,"recorded");v["received"]=rows.get(0,"received");
    v["fingerprint"]=rows.get(0,"fingerprint");v["proof"]=rows.json(0,"proof");
    return v;
}
Json locked(Connection& db,const string& d,const string& c,const string& k,std::int64_t deadline){
    key(d,c);
    check(k.size()<=64&&!k.empty()&&k.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_")==string::npos);
    auto r=db.exec(R"(SELECT result,locked::text AS stamp,deadline_ms
      FROM public.jkc_late_freeze WHERE day=$1 AND code=$2 AND run_key=$3)",{d,c,k});
    if(r.empty())return nullptr;
    check(r.get(0,"deadline_ms")==std::to_string(deadline));
    auto out=r.json(0,"result");out["locked"]=r.get(0,"stamp");out["run_key"]=k;out["deadline_ms"]=deadline;
    return out;
}
}
string fingerprint(const Bundle& b){return digest(manifest(b).dump());}
Json inspect(Pool& pool,const string& d,const string& c){
    auto db=pool.acquire();Transaction tx(db);start(db,Purpose::read);return base(db,d,c);
}
Json current(Pool& pool,const string& d,const string& c){
    auto db=pool.acquire();Transaction tx(db);start(db,Purpose::read);return view(db,d,c);
}
static Json ingest_once(Pool& pool,const Bundle& b,const string& expected){
    auto m=manifest(b);
    check(digest(m.dump())==expected);
    std::int64_t last=0;
    for(const auto& a:b.bodies){strict(a.raw);last=std::max(last,a.received_ms);}
    for(const auto& a:b.bodies)check(last-a.received_ms<=900000);
    auto db=pool.acquire();Transaction tx(db);start(db,Purpose::ingest);
    auto prior=base(db,b.day,b.code);
    check(!prior.is_null()&&prior["legacy_sha"]==b.legacy_sha&&prior["daily_sha"]==b.daily_sha);
    auto input=db.exec(R"(
      WITH art AS (SELECT $4::jsonb a,$5::jsonb b,$6::jsonb e,$7::jsonb t),
      em AS MATERIALIZED (
        SELECT x FROM art CROSS JOIN LATERAL jsonb_array_elements(e#>'{data,diff}') x
        WHERE e->>'rc'='0' AND jsonb_array_length(e#>'{data,diff}') BETWEEN 2 AND 256
      ), pair AS (
        SELECT id,o->'data' r,x, to_timestamp((x->>'f124')::bigint) ts
        FROM art CROSS JOIN LATERAL (VALUES ($2::text,a),($3::text,b)) s(id,o)
        JOIN em ON x->>'f12'=id
        WHERE o->>'code'='0' AND o#>>'{data,code}'=id
          AND o->>'datetime'=left(o#>>'{data,marketTime}',16)
          AND (o#>>'{data,marketTime}') ~ '^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}$'
          AND (o#>>'{data,marketTime}')::timestamp::date=$1::date
          AND (o#>>'{data,marketTime}')::time>=time '15:00'
          AND x->>'f13'='0' AND x->>'f297'=to_char($1::date,'YYYYMMDD')
          AND x->>'f14'=o#>>'{data,name}' AND btrim(x->>'f14')<>''
          AND (x->>'f2') ~ '^[1-9][0-9]{0,10}$'
          AND (x->>'f2')::numeric=(o#>>'{data,now}')::numeric*1000
          AND (x->>'f5') ~ '^[1-9][0-9]{0,14}$'
          AND (x->>'f5')::numeric=(o#>>'{data,volume}')::numeric
          AND (x->>'f6') ~ '^[0-9]{1,14}([.][0-9]{1,6})?$' AND (x->>'f6')::numeric>=0.005
          AND (x->>'f6')::numeric=(o#>>'{data,amount}')::numeric
          AND to_timestamp((x->>'f124')::bigint)::date=$1::date
          AND to_timestamp((x->>'f124')::bigint)::time>=time '15:00'
      ), trio AS (SELECT t->'data'->('sz'||$2) q FROM art WHERE t->>'code'='0'),
      bars AS MATERIALIZED (SELECT q,rw FROM trio CROSS JOIN LATERAL jsonb_array_elements(q->'day') rw
        WHERE q->'qt'->('sz'||$2)->>2=$2 AND jsonb_array_length(q->'day') BETWEEN 1 AND 365 AND rw->>0=$1::date::text)
      SELECT (x->>'f6')::numeric::text amount,r->>'marketTime' official,ts::text em,
             (SELECT r->>'marketTime' FROM pair WHERE id=$3) control,
             (SELECT ts::text FROM pair WHERE id=$3) control_em
      FROM pair CROSS JOIN bars JOIN public.fund_daily d ON d.code=$2 AND d.trade_date=$1
      WHERE id=$2 AND (SELECT count(*) FROM bars)=1 AND (SELECT count(*) FROM em WHERE x->>'f12' IN ($2,$3))=2
        AND (SELECT count(DISTINCT id) FROM pair)=2
        AND (rw->>1)::numeric=d.open AND (rw->>2)::numeric=d.close AND (rw->>3)::numeric=d.high
        AND (rw->>4)::numeric=d.low AND (rw->>5)::numeric=d.volume
        AND (r->>'open')::numeric=d.open AND (r->>'now')::numeric=d.close AND (r->>'high')::numeric=d.high
        AND (r->>'low')::numeric=d.low AND (r->>'volume')::numeric=d.volume
        AND (x->>'f6')::numeric BETWEEN d.low*d.volume*100 AND d.high*d.volume*100
        AND to_timestamp($8::bigint/1000.0)<=clock_timestamp()
        AND to_timestamp($9::bigint/1000.0)::date>$1::date
      )",{b.day,b.code,b.control,b.bodies[0].raw,b.bodies[1].raw,b.bodies[2].raw,b.bodies[3].raw,
            std::to_string(last),std::to_string(std::min_element(b.bodies.begin(),b.bodies.end(),
            [](auto& a,auto& b){return a.received_ms<b.received_ms;})->received_ms)});
    check(input.size()==1);
    for(auto name:{"official","em","control","control_em"})m["time_bj"][name]=input.get(0,name);
    auto add=db.exec(R"(INSERT INTO public.jkc_late_amount
      (fingerprint,day,code,legacy_sha,daily_sha,raw_cny,first_received,proof)
      VALUES($1,$2,$3,$4,$5,$6,to_timestamp($7::bigint/1000.0),$8::jsonb)
      ON CONFLICT(fingerprint) DO NOTHING RETURNING fingerprint)",
      {expected,b.day,b.code,b.legacy_sha,b.daily_sha,input.get(0,"amount"),std::to_string(last),m.dump()});
    auto v=view(db,b.day,b.code);
    v["inserted"]=!add.empty();authorize(db,Purpose::ingest);tx.commit();return v;
}
Json ingest(Pool& pool,const Bundle& b,const string& expected){
    try { return ingest_once(pool,b,expected); }
    catch(const DbError& e){ if(e.sqlstate()!="40001") throw; }
    return ingest_once(pool,b,expected);
}
static Json freeze_once(Pool& pool,const string& d,const string& c,const string& k,std::int64_t deadline){
    auto db=pool.acquire();Transaction tx(db);start(db,Purpose::freeze);
    auto old=locked(db,d,c,k,deadline);
    if(!old.is_null())return old;
    auto snapshot=view(db,d,c);
    auto added=db.exec(R"(INSERT INTO public.jkc_late_freeze(day,code,run_key,deadline_ms,result)
      SELECT $1,$2,$3,$4,$5::jsonb WHERE $4::bigint BETWEEN extract(epoch FROM clock_timestamp())*1000
      AND extract(epoch FROM clock_timestamp())*1000+300000 RETURNING locked)",
      {d,c,k,std::to_string(deadline),snapshot.dump()});
    check(added.size()==1);
    auto v=locked(db,d,c,k,deadline);authorize(db,Purpose::freeze);tx.commit();return v;
}
Json freeze(Pool& pool,const string& d,const string& c,const string& k,std::int64_t deadline){
    try { return freeze_once(pool,d,c,k,deadline); }
    catch(const DbError& e){ if(e.sqlstate()!="40001" && e.sqlstate()!="23505") throw; }
    return freeze_once(pool,d,c,k,deadline);
}
Json replay(Pool& pool,const string& d,const string& c,const string& k,std::int64_t deadline){
    auto db=pool.acquire();Transaction tx(db);start(db,Purpose::read);
    auto v=locked(db,d,c,k,deadline);check(!v.is_null());return v;
}
}
