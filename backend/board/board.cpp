#include "prefix.inc"
    string day(){
        auto result=exec(R"SQL(
          WITH ref AS (SELECT clock_timestamp() AT TIME ZONE 'Asia/Shanghai' AS bj)
          SELECT max(trade_date) FILTER(WHERE is_trading AND trade_date<bj::date),
           string_agg(CASE WHEN is_trading THEN '1' WHEN NOT is_trading THEN '0' ELSE '?' END,'' ORDER BY trade_date),
           bj::date-date '2026-12-31'
          FROM public.trade_calendar,ref WHERE trade_date BETWEEN date '2026-12-31' AND bj::date
          GROUP BY bj HAVING NOT bool_or(trade_date=bj::date AND is_trading AND bj::time>=time '09:29:50')
        )SQL");
        constexpr string_view days=
#include "days.inc"
        ;
        check(PQntuples(result.get())==1);
        int n=stoi(PQgetvalue(result.get(),0,2));
        check(n>0 && size_t(n)<days.size() && days.substr(0,n+1)==PQgetvalue(result.get(),0,1));
        return PQgetvalue(result.get(),0,0);
    }
};
struct Feed {
    Json rows,meta;
    string day;
};
string digest(const string& raw){
    unsigned char hash[32];
    SHA256(reinterpret_cast<const unsigned char*>(raw.data()),raw.size(),hash);
    string out;
    for(auto ch:hash){out+="0123456789abcdef"[ch>>4];out+="0123456789abcdef"[ch&15];}
    return out;
}
Json load(const char* name,const char* pin){
    string path=env("JKC_BOARD_DIR")+"/"+name;
    ifstream in(path,ios::binary|ios::ate);
    auto len=in.tellg();
    check(len>0 && len<=8388608);
    string raw(len,'\0');
    in.seekg(0);in.read(raw.data(),len);
    check(in.good() && digest(raw)==env(pin));
    return Json::parse(raw);
}
Feed feed;
long long timestamp(const string& value,const string& day){
    check((value.size()==25 || value.size()==32) && value.starts_with(day+"T") && value.ends_with("+08:00"));
    check(value[13]==':' && value[16]==':');
    auto digits=[&](size_t offset,size_t n){
        auto part=value.substr(offset,n);
        check(part.find_first_not_of("0123456789")==string::npos);
        return stoll(part);
    };
    long long hour=digits(11,2),minute=digits(14,2),second=digits(17,2);
    check(hour>=15 && hour<24 && minute<60 && second<60);
    if(value.size()==32)check(value[19]=='.');
    return ((hour*60+minute)*60+second)*1000000+(value.size()==32?digits(20,6):0);
}
void start_feed(){
    if(!getenv("JKC_BOARD_DIR")){
        check(!getenv("JKC_BOARD_META_SHA") && !getenv("JKC_BOARD_CLOSE_SHA") && env("JKC_BOARD_ARCHIVE_ONLY")=="1");
        return;
    }
    check(!getenv("JKC_BOARD_ARCHIVE_ONLY"));
    auto m=load("meta.json","JKC_BOARD_META_SHA");
    auto rows=load("close.json","JKC_BOARD_CLOSE_SHA");
    check(m.at("phase")=="closing" && m.at("batch_id").is_string() && m.at("batch_id")!="" &&
        rows.is_object() && !rows.empty() && rows.size()<=6000 && rows.size()==m.at("count").get<size_t>() &&
        m.at("requested").get<size_t>()>=rows.size());
    string day=m.at("trade_date"),first,last;
    string generated=m.at("generated_at");
    auto published_at=timestamp(generated,day);
    for(auto& [code,q]:rows.items()){
        check(code.size()==6 && code.find_first_not_of("0123456789")==string::npos && q.value("code",code)==code &&
          q.at("batch_id")==m.at("batch_id") && q.at("trade_date")==day);
        string ts=q.at("timestamp");
        auto at=timestamp(ts,day);
        check(at<=published_at+30000000 && at<=54600000000LL);
        for(auto k:{"volume","realtime_amount","realtime_price"}){
            const auto& x=q.at(k);
            check(x.is_null() || (x.is_number() && x>=0));
        }
        auto state=q.at("suspension_status");
        check(state=="unknown" || state=="suspended" || state=="trading");
        check((state=="trading")==bool(pos(q["realtime_price"])&&pos(q["volume"])));
        if(first.empty() || at<timestamp(first,day))first=ts;
        if(last.empty() || at>timestamp(last,day))last=ts;
    }
    check(m.at("source_time")==last && m.at("oldest_time")==first);
    feed={move(rows),move(m),day};
}
// The legacy publisher remains the sole owner of Redis, never pass browser input.
bool published(const string& day){
    httplib::Client client("127.0.0.1",8000);
    client.set_connection_timeout(0,200000);
    client.set_read_timeout(1,500000);
    client.set_follow_location(false);
    string payload;
    auto res=client.Get("/api/v1/funds/165512",[&](const char* data,size_t n){
        if(payload.size()+n>262144)return false;
        payload.append(data,n);return true;
    });
    check(res && res->status==200);
    auto j=Json::parse(payload);
    const auto& m=j.at("data").at("meta");
    check(j.at("code")==0 && j.at("data").at("code")=="165512" && m.at("latest_trading_date")==day &&
        m.at("data_type")=="closing" && m.at("realtime_available")==false);
    if(m.at("batch_id").is_null() && m.at("source_time").is_null()){
        // No silent fallback while the registered closing packet is still expected.
        check(feed.day.empty());
        return false;
    }
    check(day==feed.day && m.at("batch_id")==feed.meta.at("batch_id") && m.at("source_time")==feed.meta.at("source_time"));
    return true;
}
struct Item {bool valued;double amount;string data;};
string render(const string& filter){
    Database db;
    const auto day=db.day();
    const bool detail=filter.size()==6;
    const char* arg[]={filter.c_str()};
    auto raw=db.exec(query,arg);
    int count=PQntuples(raw.get());
    const int limit=detail?1:filter=="LOF"?600:2400;
    check(count>0 && count<=limit);
    auto holdings=detail?db.exec("SELECT holdings,quarter FROM public.fund_holdings WHERE code=$1",arg):decltype(raw){nullptr,PQclear};
    db.exec("COMMIT");
    bool active=published(day);
    vector<Item> rows;
    string previous;
    Json record;
    for(int i=0;i<count;i++){
        auto r=Json::parse(PQgetvalue(raw.get(),i,0));
        string code=r.at("code");
        check(code.size()==6 && code>previous && code.find_first_not_of("0123456789")==string::npos);
        previous=code;
        if(active && feed.rows.contains(code))merge(r,feed.rows.at(code),day);
        normalize(r,day);
        if(detail)record=move(r);
        else rows.push_back({r["amount"].is_number(),r["amount"].is_number()?r["amount"].get<double>():0,r.dump()});
    }
    db.exec("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
    check(day==db.day() && PQntuples(db.exec(guard).get())==1);
    auto clock=db.exec("SELECT to_char(clock_timestamp() AT TIME ZONE 'Asia/Shanghai','YYYY-MM-DD\"T\"HH24:MI:SS.US')||'+08:00'");
    string now=PQgetvalue(clock.get(),0,0);
    db.exec("COMMIT");
    Json m={{"generated_at",now},{"data_timestamp",now},{"latest_trading_date",day},{"data_type","closing"},
         {"realtime_available",false},{"batch_id",nullptr},{"source_time",nullptr}};
    if(active){m["batch_id"]=feed.meta.at("batch_id");m["source_time"]=feed.meta.at("source_time");}
    if(detail){
        if(PQntuples(holdings.get())){
            check(PQntuples(holdings.get())==1);
            record["holdings"]=PQgetisnull(holdings.get(),0,0)?Json(nullptr):Json::parse(PQgetvalue(holdings.get(),0,0));
            record["holding_quarter"]=PQgetisnull(holdings.get(),0,1)?Json(nullptr):Json(PQgetvalue(holdings.get(),0,1));
        }
        record["meta"]=move(m);
        return Json{{"code",0},{"message","success"},{"data",record}}.dump();
    }
    stable_sort(rows.begin(),rows.end(),[](const Item&a,const Item&b){
        return a.valued!=b.valued?a.valued:a.amount>b.amount;
    });
    m.update(Json{{"total",count},{"page",1},{"total_pages",1},{"size",limit}});
    string out="{\"code\":0,\"message\":\"success\",\"meta\":"+m.dump()+",\"data\":[";
    for(const auto& r:rows){if(out.back()!='[')out+=',';out+=r.data;}
    return out+"]}";
}
void handle(const httplib::Request& req,httplib::Response& res){
    try {
        check(req.method=="GET" && !req.has_header("Cookie") && !req.has_header("Authorization") && req.body.empty());
        if(req.has_header("Origin")){
            auto origin=req.get_header_value("Origin");
            check(req.get_header_value_count("Origin")==1 && (origin=="https://www.jinkuaicha.com" || origin=="https://jinkuaicha.com"));
            res.set_header("Access-Control-Allow-Origin",origin);
        }
        string path="/api/v1/funds";
        string result;
        if(req.target=="/ready"){
            auto day=Database{}.day();
            result=Json{{"day",day},{"batch",published(day)}}.dump();
        }else if(req.target==path+"?page=1&size=600&filter_mode=lof")result=render("LOF");
        else if(req.target==path+"?page=1&size=2400&filter_mode=etf")result=render("ETF");
        else{
            check(req.matches.size()==2 && req.target==path+"/"+req.matches[1].str());
            result=render(req.matches[1].str());
        }
        res.set_content(result,"application/json");
    }catch(...){res.status=503;res.set_content("{\"code\":503}","application/json");}
}
}
int main(){
    try{
        rlimit limit{0,0};
        check(geteuid()!=0 && setrlimit(RLIMIT_CORE,&limit)==0);
        for(auto k:{"PGHOSTADDR","PGUSER","PGSERVICE","PGSERVICEFILE","PGOPTIONS","PGPASSWORD","PGPASSFILE"})check(!getenv(k));
        check(setenv("PGPASSFILE","/nonexistent/jkc-board-no-passfile",1)==0);
        start_feed();
        check(feed.day.empty() || feed.day==Database{}.day());
        if(feed.day.empty())Database{}.day();
        httplib::Server server;
        server.new_task_queue=[](){return new httplib::ThreadPool(2,4);};
        server.set_keep_alive_max_count(1).set_read_timeout(2,0).set_write_timeout(2,0).set_payload_max_length(1);
        server.set_default_headers({{"Cache-Control","no-store"},{"Vary","Origin"},{"X-JKC-Read","board-1"}});
        server.Get("/ready",handle);
        server.Get("/api/v1/funds",handle);
        server.Get(R"(/api/v1/funds/([0-9]{6}))",handle);
        return server.listen("127.0.0.1",18191)?0:2;
    }catch(...){cerr<<"board reader not ready\n";return 2;}
}
