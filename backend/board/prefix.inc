// Isolated history compatibility reader. No credentials, task state or writes.
#include <httplib.h>
#include <fstream>
#include <openssl/sha.h>
#include <algorithm>
#include <mutex>
#include <chrono>
#include <set>
#include <sys/stat.h>
#include <libpq-fe.h>
#include <nlohmann/json.hpp>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <sys/resource.h>
#include <unistd.h>
namespace {
using Json=nlohmann::json;
using namespace std;
constexpr char query[]=
#include "market.inc"
;
constexpr char guard[]=R"SQL(
WITH req(rel,cols) AS (VALUES
 ('public.fund_snapshot'::regclass,ARRAY['code','name','fund_type','market','trade_date','category']),
 ('public.fund_daily'::regclass,ARRAY['code','trade_date','close','nav','nav_date','volume','amount','change_pct','float_share','turnover_rate','data_source','suspension_status']),
 ('public.fund_fee'::regclass,ARRAY['code','purchase_fee_rate','redemption_fee_rate','purchase_limit','purchase_status','redeem_status','fetched_at']),
 ('public.fund_info'::regclass,ARRAY['code','aum']),
 ('public.fund_category'::regclass,ARRAY['code','category']),
 ('public.fund_holdings'::regclass,ARRAY['code','quarter','holdings']),
 ('public.trade_calendar'::regclass,ARRAY['trade_date','is_trading']))
SELECT 1 FROM pg_roles u WHERE rolname=current_user AND current_user='jkc_board_reader'
 AND session_user=current_user AND NOT (rolsuper OR rolcreaterole OR rolcreatedb OR rolreplication OR rolbypassrls)
 AND current_setting('transaction_read_only')='on'
 AND NOT has_schema_privilege('public','CREATE')
 AND NOT has_database_privilege(current_database(),'CREATE')
 AND NOT EXISTS (SELECT FROM pg_auth_members WHERE member=u.oid)
 AND NOT EXISTS (SELECT FROM req JOIN pg_class c ON c.oid=rel WHERE c.relowner=u.oid OR c.relrowsecurity
   OR c.relkind NOT IN ('r','p','m') OR has_table_privilege(rel,'SELECT,INSERT,UPDATE,DELETE,TRUNCATE,REFERENCES,TRIGGER')
   OR has_any_column_privilege(rel,'INSERT,UPDATE,REFERENCES'))
 AND NOT EXISTS (SELECT FROM req CROSS JOIN LATERAL unnest(cols) col
    WHERE NOT has_column_privilege(rel,col,'SELECT'))
 AND NOT EXISTS (SELECT FROM req JOIN pg_attribute a ON a.attrelid=rel WHERE a.attnum>0 AND NOT a.attisdropped
   AND (has_column_privilege(rel,a.attnum,'SELECT WITH GRANT OPTION') OR
    (has_column_privilege(rel,a.attnum,'SELECT') AND NOT (a.attname=ANY(cols)))))
)SQL";
void check(bool ok){if(!ok) throw runtime_error("unavailable");}
#include "normalize.hpp"
string env(const char* k){auto v=getenv(k);check(v && *v);return v;}
struct Database {
    unique_ptr<PGconn,decltype(&PQfinish)> db{nullptr,PQfinish};
    auto exec(const char* stmt,const char** values=nullptr) {
        unique_ptr<PGresult,decltype(&PQclear)> result(
            PQexecParams(db.get(),stmt,values?1:0,nullptr,values,nullptr,nullptr,0),PQclear);
        check(result && (PQresultStatus(result.get())==PGRES_TUPLES_OK || PQresultStatus(result.get())==PGRES_COMMAND_OK));
        return result;
    }
    Database() {
        static const string host=env("PGHOST"),port=env("PGPORT"),name=env("PGDATABASE");
        check(host[0]=='/' && host.find(',')==string::npos && port.size()<=5 && port.find_first_not_of("0123456789")==string::npos && stoi(port)>0 && stoi(port)<=65535);
        check(name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-")==string::npos);
        const char* keys[]={"host","port","dbname","user","options","application_name","connect_timeout",nullptr};
        const char* vals[]={host.c_str(),port.c_str(),name.c_str(),"jkc_board_reader",
           "-c default_transaction_read_only=on -c search_path=pg_catalog -c statement_timeout=1700ms -c lock_timeout=100ms -c timezone=UTC -c datestyle=ISO,YMD -c jit=off -c work_mem=2MB -c max_parallel_workers_per_gather=0",
           "jkc_board_read","2",nullptr};
        db.reset(PQconnectdbParams(keys,vals,0));
        check(db && PQstatus(db.get())==CONNECTION_OK && !PQconnectionUsedPassword(db.get()));
        exec("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
        check(PQntuples(exec(guard).get())==1);
    }
