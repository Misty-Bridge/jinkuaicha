// Isolated history compatibility reader. No credentials, task state or writes.
#include <httplib.h>
#include "supplement.hpp"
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
constexpr char query[] =
#include "query.inc"
;
constexpr char guard[]=R"SQL(
WITH req(rel,cols) AS (VALUES
 ('public.fund_daily'::regclass,ARRAY['code','trade_date','close','nav','nav_date','volume','amount','change_pct','float_share','turnover_rate','data_source']),
 ('public.fund_est_nav'::regclass,ARRAY['code','trade_date','est_nav','est_change_pct','nav','snapshot_time']))
SELECT 1 FROM pg_roles u WHERE rolname=current_user AND current_user='jkc_chart_reader'
 AND session_user=current_user AND NOT (rolsuper OR rolcreaterole OR rolcreatedb OR rolreplication OR rolbypassrls)
 AND current_setting('transaction_read_only')='on'
 AND NOT has_schema_privilege('public','CREATE')
 AND NOT has_database_privilege(current_database(),'CREATE')
 AND NOT EXISTS (SELECT FROM pg_auth_members WHERE member=u.oid)
 AND NOT EXISTS (SELECT FROM req JOIN pg_class c ON c.oid=rel WHERE c.relowner=u.oid OR c.relrowsecurity
   OR c.relkind NOT IN ('r','p') OR has_table_privilege(rel,'SELECT,INSERT,UPDATE,DELETE,TRUNCATE,REFERENCES,TRIGGER')
   OR has_any_column_privilege(rel,'INSERT,UPDATE,REFERENCES'))
 AND NOT EXISTS (SELECT FROM req CROSS JOIN LATERAL unnest(cols) col
    WHERE NOT has_column_privilege(rel,col,'SELECT'))
 AND NOT EXISTS (SELECT FROM req JOIN pg_attribute a ON a.attrelid=rel WHERE a.attnum>0 AND NOT a.attisdropped
   AND (has_column_privilege(rel,a.attnum,'SELECT WITH GRANT OPTION') OR
    (has_column_privilege(rel,a.attnum,'SELECT') AND NOT (a.attname=ANY(cols)))))
)SQL";
void check(bool ok){if(!ok) throw runtime_error("unavailable");}
string env(const char* k){auto v=getenv(k);check(v && *v);return v;}
struct Database {
    unique_ptr<PGconn,decltype(&PQfinish)> db{nullptr,PQfinish};
    auto exec(const char* stmt,const char** values=nullptr) {
        unique_ptr<PGresult,decltype(&PQclear)> result(
            PQexecParams(db.get(),stmt,values?2:0,nullptr,values,nullptr,nullptr,0),PQclear);
        check(result && (PQresultStatus(result.get())==PGRES_TUPLES_OK || PQresultStatus(result.get())==PGRES_COMMAND_OK));
        return result;
    }
    Database() {
        static const string host=env("PGHOST"),port=env("PGPORT"),name=env("PGDATABASE");
        check(host[0]=='/' && host.find(',')==string::npos && port.size()<=5 && port.find_first_not_of("0123456789")==string::npos && stoi(port)>0 && stoi(port)<=65535);
        check(name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-")==string::npos);
        const char* keys[]={"host","port","dbname","user","options","application_name","connect_timeout",nullptr};
        const char* vals[]={host.c_str(),port.c_str(),name.c_str(),"jkc_chart_reader",
           "-c default_transaction_read_only=on -c search_path=pg_catalog -c statement_timeout=1200ms -c lock_timeout=100ms -c timezone=UTC -c datestyle=ISO,YMD -c jit=off -c work_mem=2MB -c max_parallel_workers_per_gather=0",
           "jkc_chart_read","2",nullptr};
        db.reset(PQconnectdbParams(keys,vals,0));
        check(db && PQstatus(db.get())==CONNECTION_OK && !PQconnectionUsedPassword(db.get()));
        exec("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
        check(PQntuples(exec(guard).get())==1);
    }
    Json read(const string& code,const string& days) {
        const char* args[]={code.c_str(),days.c_str()};
        auto data=exec(query,args);
        int n=PQntuples(data.get());
        check(n<=stoi(days));
        Json points=Json::array();
        for(int i=0;i<n;++i){
            Json r=Json::parse(PQgetvalue(data.get(),i,0));
            for(const auto& [key,value]:r.items()){
                if(key!="date" && key!="nav_date" && key!="price_basis" && key!="price_date" && key!="price_source" && key!="est_nav_time")
                    check(value.is_null()||value.is_number());
            }
            r["est_nav_error"]=nullptr;
            if(r["est_nav"].is_number() && r["est_nav_realized"].is_number()){
                double nav=r["est_nav_realized"].get<double>();
                double error=(r["est_nav"].get<double>()-nav)/nav*100;
                char tmp[96];
                auto end=to_chars(tmp,tmp+sizeof(tmp),error,chars_format::fixed,4);
                check(isfinite(error) && end.ec==errc{});
                r["est_nav_error"]=stod(string(tmp,end.ptr));
            }
            points.push_back(move(r));
        }
        if (!points.empty() && PQntuples(exec(jkc::history::available).get())==1) {
            auto first=points.front().at("date").get<string>();
            const char* keys[]={code.c_str(),first.c_str()};
            auto extra=exec(jkc::history::lookup,keys);
            for (int i=0;i<PQntuples(extra.get());++i)
                jkc::history::overlay(points,Json::parse(PQgetvalue(extra.get(),i,0)));
        }
        exec("COMMIT");
        return {{"code",0},{"message","success"},{"data",move(points)}};
    }
};
void handle(const httplib::Request& req,httplib::Response& res){
    try {
        check(req.method=="GET" && !req.has_header("Cookie") && !req.has_header("Authorization") && req.body.empty());
        if(req.has_header("Origin")){
            auto origin=req.get_header_value("Origin");
            check(req.get_header_value_count("Origin")==1 && (origin=="https://www.jinkuaicha.com" || origin=="https://jinkuaicha.com"));
            res.set_header("Access-Control-Allow-Origin",origin);
        }
        if(req.target=="/ready"){
            Database db;
            db.read("000000","7");
            res.set_content("{\"ready\":true}","application/json");
            return;
        }
        string code=req.matches[1].str(),days=req.get_param_value("days");
        check(req.target=="/api/v1/funds/"+code+"/chart?days="+days &&
              (days=="7" || days=="30" || days=="90" || days=="180" || days=="365"));
        auto result=Database{}.read(code,days);
        res.set_content(result.dump(),"application/json");
    }catch(...){res.status=503;res.set_content("{\"code\":503}","application/json");}
}
}
int main(){
    try{
        rlimit limit{0,0};
        check(geteuid()!=0 && setrlimit(RLIMIT_CORE,&limit)==0);
        for(auto k:{"PGHOSTADDR","PGUSER","PGSERVICE","PGSERVICEFILE","PGOPTIONS","PGPASSWORD","PGPASSFILE"})check(!getenv(k));
        check(setenv("PGPASSFILE","/nonexistent/jkc-chart-no-passfile",1)==0);
        Database{}.read("000000","7");
        httplib::Server server;
        server.new_task_queue=[](){return new httplib::ThreadPool(2,4);};
        server.set_keep_alive_max_count(1).set_read_timeout(2,0).set_write_timeout(2,0).set_payload_max_length(1);
        server.set_default_headers({{"Cache-Control","no-store"},{"Vary","Origin"},{"X-JKC-Read","chart-1"}});
        server.Get("/ready",handle);
        server.Get(R"(/api/v1/funds/([0-9]{6})/chart)",handle);
        return server.listen("127.0.0.1",18192)?0:2;
    }catch(...){cerr<<"chart reader not ready\n";return 2;}
}
