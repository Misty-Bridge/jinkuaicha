// Local generated events. No retrieval, database, credentials or live user files.
#include "levels.hpp"
#include "../cn_calendar.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <unistd.h>
#include <sys/resource.h>

using namespace std;
using namespace jkc::ingest;
using namespace idx::delivery;
namespace fs=std::filesystem;

static int ncheck=0;
void expect(bool ok,const string& m){
    if(!ok)throw runtime_error("assertion "+to_string(ncheck+1)+": "+m);
    ++ncheck;
}
Ms ms(const string& text){return 1000*quote_time(text);}
namespace cal=jkc::calendar;
static string prior(const string& text){
    auto t=midnight(iso(text))*1000;
    for(int days=1;days<=18;++days){
        t-=86400000;
        if(idx::cn_session(cal::local_day(t)).value())return ymd(t);
    }
    throw runtime_error("no fixture session");
}
// Isolated fictional papers only. These pins are deliberately different
// from every approved annual exchange package and never leave the fixture.
static J test_schedule(int year,bool false_close=false){
    auto start=cal::as_day(year),end=cal::as_day(year+1);
    J days=J::object(),sources=J::object();
    int count=0;
    for(auto d=start;d<end;d+=chrono::days{1}){
        bool open=idx::cn_session(d).value();
        if(false_close&&cal::ymd(d)=="2027-01-04")open=false;
        days[cal::ymd(d)]=open;
        count+=int(open);
    }
    for(bool shanghai:{true,false}){
        const string name=shanghai?"sse":"szse";
        sources[name]={{"url",cal::official_url(year,shanghai)},
            {"sha256",sha256("fictional-test-document-"+name+to_string(year))},
            {"calendar_sha256",idx::delivery::hash(days)},{"fetched_ms",ms("20261228120000")},
            {"document_date",year==2026?"2025-12-22":shanghai?"2026-12-24":"2026-12-23"}};
    }
    J doc={{"schema","cn.exchange.calendar.v1"},{"scope","schedule"},{"timezone","Asia/Shanghai"},
        {"year",year},{"valid_from",cal::ymd(start)},{"valid_until",cal::ymd(end-chrono::days{1})},
        {"days",days},{"sources",sources},{"open_days",count},{"closed_days",days.size()-count},
        {"verified_ms",ms("20261228120100")},{"usable_from_ms",ms("20261228120100")}};
    doc["version"]=cal::compute_version(doc);
    return doc;
}
struct Fixture {
    const string d,p,a;
    const string series=sha256("paper-series");
    Path root,x;
    Ms current=ms(d+"102945");
    Ms seq=0;
    vector<string> ids;
    J auth,identity;
    Fixture(vector<string> scope={"sh000300","sh000012:lag1"},string day="20271224")
        :d(std::move(day)),p(prior(d)),a(prior(p)),ids(std::move(scope)){
        string name=(fs::temp_directory_path()/"ml10-synthetic-XXXXXX").string();
        if(!mkdtemp(name.data()))throw runtime_error("tmp");
        root=name;x=root/"indices";
        folder(root/"selection",true);
        folder(root/"calendar",true);
        J versions=J::object();
        for(int year:{2026,2027}){
            auto doc=test_schedule(year);
            versions[to_string(year)]=doc.at("version");
            save(root/"calendar"/(to_string(year)+".json"),compact(doc),false);
        }
        save(root/"calendar/approved.json",compact({{"schema","cn.exchange.approval.v1"},
            {"versions",versions}}),false);
        folder(x,true);folder(x/"inbox",true);
        auth={{"schema","ml10.grant.v1"},{"scope","forward"},{"series",series},{"source","fixture"},
              {"approved_ms",current-500000000},{"expires_ms",current+86400000},
              {"allow_internal",true},{"allow_derived_display",true},{"ids",ids},
              {"policy_sha256",sha256("synthetic-policy")}};
        identity={{"scope","forward"},{"ids",ids},{"series",series}};
        save(root/"selection/identity.json",compact(identity),false);
        save(x/"authorization.json",compact(auth),false);
    }
    ~Fixture(){error_code ec;fs::remove_all(root,ec);}
    J item(const string& symbol,const string& day,const string& points,string stamp="150000"){
        auto id=base_id(symbol);
        const bool bond=id=="sh000012"||id=="sh000013"||id=="sh000022"||id=="sh000061";
        string basis=bond?"bond":id.starts_with("c")?"total":"price";
        Ms t=ms(day+stamp);
        J row={{"id",id},{"day",day},{"basis",basis},{"currency","CNY"},{"unit","index_points"},
               {"level",points},{"evidence",stamp=="150000"?"official_final":"intraday"},
               {"source_ms",t},{"first_visible_ms",t+200},{"received_ms",t+300},{"validated_ms",t+400},
               {"expires_ms",current+10LL*86400000},{"raw_sha256",sha256(day+id+points+stamp)}};
        row["version"]=idx::delivery::hash(row);
        return row;
    }
    J change(J row,string points){
        row["supersedes"]=row.at("version");
        row["first_visible_ms"]=current-300;row["received_ms"]=current-200;row["validated_ms"]=current-100;
        row["raw_sha256"]=sha256(points+str(row,"version"));
        if(points.empty()){row.erase("level");row.erase("previous_close");row["withdrawn"]=true;}
        else{row["level"]=points;row.erase("withdrawn");}
        row["version"]=idx::delivery::hash(row);
        return row;
    }
    string send(const J& rows,Ms n=0){
        if(!n)n=++seq;
        J batch={{"schema","ml10.level.v1"},{"series",series},{"source","fixture"},{"sequence",n},{"items",rows}};
        auto bytes=compact(batch);
        save(x/"inbox"/(to_string(n)+".json"),bytes,true);
        save(x/"inbox/head.json",compact({{"sequence",n},{"sha256",sha256(bytes)}}),true);
        return bytes;
    }
    J run(string op="sync",string arg=""){
        return execute(root,op,arg,[&](){return current;});
    }
    J at_slot(string v="1030"){return run("prepare",v);}
    void ok(const J& o){
        expect(o.at("status")=="ready"&&o.at("authorized")==true,o.at("status").get<string>());
    }
    void bad(const J& o,string why=""){
        expect(o.at("authorized")==false&&!o.contains("indices")&&!o.contains("rows"),o.dump());
        if(!why.empty())expect(o.at("status")==why,why+" got "+o.dump());
    }
    J pilot(){
        auto current_row=item("sh000300",d,"103","102940");
        current_row["previous_close"]="100.00";
        send(J::array({item("sh000300",p,"100"),item("sh000012",p,"51"),
                       item("sh000012",a,"50"),current_row}));
        return current_row;
    }
};

static void lifecycle(){
    Fixture f;
    f.bad(f.at_slot(),"awaiting_source");
    auto original=f.pilot();
    f.bad(f.at_slot(),"retry_sync");
    auto initial=f.run();f.ok(initial);expect(initial["changed"]==4,"changes");
    auto first=f.at_slot();f.ok(first);
    auto columns=first.at("indices").at("columns");
    expect(columns.size()==2&&columns[0]["id"]=="sh000300"&&columns[1]["id"]=="sh000012:lag1","order");
    expect(abs(columns[0].at("return").get<double>()-.03)<1e-14&&
           abs(columns[1].at("return").get<double>()-.02)<1e-14,"two legs");
    expect(columns[0]["source_ms"]==ms(f.d+"102940")&&columns[1]["source_ms"]==ms(f.p+"150000"),"lag");
    auto ack=f.run();
    expect(ack["replay"]==true&&ack["changed"]==0,"sync replay");
    f.current+=1000;
    auto repeat=original;
    repeat["received_ms"]=f.current-500;repeat["validated_ms"]=f.current-400;
    f.send(J::array({repeat}));
    auto next=f.run();f.ok(next);
    expect(next["duplicates"]==1&&next["changed"]==0,"same event new batch");
    auto after=f.at_slot();f.ok(after);
    expect(after["indices"]==first["indices"],"no clock refresh");
    auto correction=f.change(original,"104");
    f.send(J::array({correction}));
    f.bad(f.at_slot(),"retry_sync");
    f.ok(f.run());
    auto revised=f.at_slot();f.ok(revised);
    expect(abs(revised["indices"]["columns"][0]["return"].get<double>()-.04)<1e-14,"revision");
    expect(revised["indices"]["version"]!=first["indices"]["version"],"digest change");
    f.current+=1000;
    auto cancelled=f.change(correction,"");
    f.send(J::array({cancelled}));f.ok(f.run());
    f.bad(f.at_slot(),"withdrawn");
    f.current+=1000;
    auto restored=f.change(cancelled,"105");
    f.send(J::array({restored}));f.ok(f.run());f.ok(f.at_slot());
    f.send(J::array({f.item("sh000300",f.d,"100","102930")}));
    f.bad(f.run(),"old_event");
    f.bad(f.at_slot(),"retry_sync");
    expect(!parse(read_file(f.x/"out/1030.json")).contains("indices"),"old output cleared");
}

static void intraday(){
    for(string time:{"1030","1130","1430","1505"}){
        Fixture f({"sh000300","sz399006"});
        auto target=ms(f.d+time+"00");
        f.current=target-15;
        string stamp=time=="1030"?"102950":time=="1130"?"112950":time=="1430"?"142950":"150000";
        f.send(J::array({f.item("sh000300",f.p,"100"),f.item("sz399006",f.p,"100"),
                         f.item("sh000300",f.d,"110",stamp),f.item("sz399006",f.d,"95",stamp)}));
        f.ok(f.run());
        auto result=f.at_slot(time);f.ok(result);
        expect(result["cutoff_ms"]==target&&result["day"]==f.d,"cutoff");
        expect(result["indices"]["columns"][1]["evidence"]==(time=="1505"?"official_final":"intraday"),"type");
        f.current=target+1;
        f.bad(f.at_slot(time),"late");
    }
    Fixture f({"sh000300","sz399006"});
    f.send(J::array({f.item("sh000300",f.p,"100"),f.item("sz399006",f.p,"100"),
                     f.item("sh000300",f.d,"110","102805"),f.item("sz399006",f.d,"120","102940")}));
    f.ok(f.run());
    f.bad(f.at_slot(),"asynchronous");
    Fixture g({"sh000300"});
    g.send(J::array({g.item("sh000300",g.p,"100"),g.item("sh000300",g.d,"110","102759")}));
    g.ok(g.run());g.bad(g.at_slot(),"stale");
}

static void errors(){
    for(string reason:{"proof","wrong_date","late_first","expired","no_basis","currency","bad_value",
                       "same_id","missing_day","previous_close","invalid_scope","source_rewrite",
                       "revision","grant","receipt","incomplete","delay","withdrawn","stale_head","gap"}){
        Fixture f({"sh000300"});
        auto a=f.item("sh000300",f.d,"103","102940"),b=f.item("sh000300",f.p,"100");
        if(reason=="proof")a["raw_sha256"]="bad";
        if(reason=="wrong_date")a["day"]=f.p;
        if(reason=="late_first")a["first_visible_ms"]=f.current+1;
        if(reason=="expired")a["expires_ms"]=f.current-1;
        if(reason=="no_basis")a["basis"]="total";
        if(reason=="currency")a["currency"]="USD";
        if(reason=="bad_value")a["level"]="0.0";
        if(reason=="previous_close")a["previous_close"]="99.98";
        if(reason=="invalid_scope"){
            f.auth["allow_derived_display"]=false;
            save(f.x/"authorization.json",compact(f.auth),true);
        }
        if(reason=="delay")a["validated_ms"]=f.current+1;
        if(reason=="withdrawn")a["withdrawn"]=true;
        auto rows=J::array({b,a});
        if(reason=="same_id")rows.push_back(a);
        if(reason=="incomplete")rows=J::array({b});
        if(reason=="missing_day")rows=J::array({a});
        auto wire=f.send(rows);
        auto ack=f.run();
        if(ack["status"]!="ready"){
            f.bad(ack);
            expect(!fs::exists(f.x/"private/state.json"),"partial commit");
            continue;
        }
        if(reason=="grant"){
            f.auth["allow_internal"]=false;
            save(f.x/"authorization.json",compact(f.auth),true);
        }
        if(reason=="receipt")save(f.x/"private/journal/1.json",wire,true);
        if(reason=="source_rewrite"){
            a["level"]="120";f.send(J::array({a}),1);f.bad(f.run(),"sequence_conflict");
        }
        if(reason=="revision"){
            a["level"]="104";a["version"]=sha256("new");f.send(J::array({a}));f.bad(f.run(),"unlinked_revision");
        }
        if(reason=="gap"){f.send(J::array({a}),3);f.bad(f.run());}
        if(reason=="stale_head"){
            f.send(J::array({a}));f.ok(f.run());f.send(rows,1);f.bad(f.run(),"rollback");
        }
        f.bad(f.at_slot());
    }
}

static void calendar_cases(){
    const vector<string> ids={"sh000300","sh000012:lag1"};
    Fixture f(ids,"20270104");
    expect(f.p=="20261231"&&f.a=="20261230","cross year");
    f.pilot();f.ok(f.run());
    auto ok=f.at_slot();f.ok(ok);
    expect(ok.at("calendar_versions").size()==2&&
        ok.at("indices").at("previous_session")=="20261231","cross year version pins");
    f.bad(f.run("history",f.p),"calendar_unconfirmed");
    for(string holiday:{"20270101","20270102","20270103","20270205","20270213","20270214"}){
        Fixture closed(ids,holiday);
        closed.send(J::array({closed.item("sh000300",closed.p,"100")}));
        closed.ok(closed.run());closed.bad(closed.at_slot(),"closed");
    }
    auto file=f.root/"calendar/approved.json";
    auto annual=f.root/"calendar/2027.json";
    const auto original=read_file(file);
    auto pins=parse(original);
    pins["versions"].erase("2026");
    save(file,compact(pins),true);
    f.bad(f.at_slot(),"calendar_unconfirmed");
    save(file,original,true);
    auto doc=test_schedule(2027);
    doc["days"]["2027-01-04"]=false;
    save(annual,compact(doc),true);
    f.bad(f.at_slot(),"calendar_invalid");
    auto bind=[&](J value){
        value["version"]=cal::compute_version(value);
        pins=parse(original);
        pins["versions"]["2027"]=value.at("version");
        save(annual,compact(value),true);
        save(file,compact(pins),true);
    };
    bind(test_schedule(2027,true));
    f.bad(f.at_slot(),"calendar_conflict");
    doc=test_schedule(2027);
    doc["usable_from_ms"]=doc["verified_ms"]=f.current+1;
    bind(doc);
    f.bad(f.at_slot(),"calendar_invalid");
    doc=test_schedule(2027);
    doc["usable_from_ms"]=doc["verified_ms"]=f.current-1;
    bind(doc);
    f.bad(f.at_slot(),"calendar_revision");
    bind(test_schedule(2027));
    f.ok(f.at_slot());
    Markets pinned(f.root,f.current);
    expect(pinned.open(f.d),"recovered calendar");
    save(file,original+"\n",true);
    bool blocked=false;
    try{pinned.confirm(f.current);}catch(const Block& e){blocked=string(e.what())=="calendar_changed";}
    expect(blocked,"approval changed mid-call");
    fs::remove(file);
    f.bad(f.at_slot(),"calendar_approval");
}

static void handoff(){
    Fixture f({"sh000300"},"20270105");
    auto inbox=f.x/"inbox";
    auto wall=[&](){return f.current;};
    auto rejected=[&](const auto& wire,const string& reason){
        bool fail=false;
        try{deliver(f.root,wire,wall);}catch(const Block& ex){fail=reason==ex.what();}
        expect(fail,"delivery "+reason);
    };
    auto row=f.item("sh000300",f.d,"101","102940");
    J batch={{"schema","ml10.level.v1"},{"series",f.series},{"source","fixture"},{"sequence",1},
             {"items",J::array({f.item("sh000300",f.p,"100"),row})}};
    const auto raw=compact(batch);
    {
        Lock held(inbox/"producer.lock");
        rejected(raw,"busy");
    }
    auto bad=batch;
    bad["items"][0]["unknown"]="field";
    rejected(compact(bad),"unknown_field");
    bad=batch;bad["source"]="unapproved";rejected(compact(bad),"origin");
    bad=batch;bad["sequence"]=2;rejected(compact(bad),"sequence_gap");
    bad=batch;bad["items"][1]["source_ms"]=f.current+1;rejected(compact(bad),"source_clock");
    rejected(string(max_batch+1,'x'),"batch_size");
    expect(!fs::exists(inbox/"head.json")&&!fs::exists(inbox/"1.json"),"nothing posted");
    save(inbox/"1.json",raw,false); // interrupted atomic handoff
    f.bad(f.run(),"awaiting_source");
    auto posted=deliver(f.root,raw,wall);
    expect(posted.at("head")==1&&!posted.at("replay").get<bool>(),"head recovery");
    f.ok(f.run());
    auto initial=f.at_slot();f.ok(initial);
    expect(initial.at("calendar_versions").size()==2,"year boundary, price only");
    expect(deliver(f.root,raw,wall)["replay"]==true,"duplicate handoff");
    rejected(raw+"\n","sequence_conflict");
    batch["sequence"]=2;
    auto amended=f.change(row,"102");
    batch["items"]=J::array({amended});
    auto second=compact(batch);
    auto old_state=read_file(f.x/"private/state.json");
    expect(deliver(f.root,second,wall)["head"]==2,"second");
    f.bad(f.at_slot(),"retry_sync");
    f.ok(f.run());
    auto new_state=read_file(f.x/"private/state.json");
    save(f.x/"private/state.json",old_state,true); // interrupted ledger pointer update
    f.current+=100;
    f.ok(f.run());
    expect(read_file(f.x/"private/state.json")==new_state,"receipt clocks survive recovery");
    expect(deliver(f.root,raw,wall).at("head")==2,"prior replay does not rewind");
    f.ok(f.at_slot());
    f.current+=900;
    batch["sequence"]=3;
    batch["items"]=J::array({f.change(amended,"150")});
    deliver(f.root,compact(batch),wall);
    f.ok(f.run());
    f.bad(f.at_slot(),"return_limit");
    auto h=read_file(inbox/"head.json");
    save(inbox/"3.json",raw,true);
    rejected(raw,"head_digest");
    expect(read_file(inbox/"head.json")==h,"no mutation on conflict");
}
static void catchup(){
    Fixture f({"sh000300"});
    auto repeated=J::array({f.item("sh000300",f.p,"100")});
    for(int n=0;n<512;++n)f.send(repeated);
    f.send(J::array({f.item("sh000300",f.d,"101","102940")}));
    auto partial=f.run();
    expect(partial["cursor"]==512&&partial["target"]==513&&partial["status"]=="catch_up"&&
           partial["authorized"]==false&&partial["allow_derived_display"]==false&&
           partial["changed"]==1&&partial["duplicates"]==511,"bounded catchup");
    f.bad(f.at_slot(),"retry_sync");
    auto last=f.run();f.ok(last);
    expect(last["cursor"]==513&&last["changed"]==1,"catchup complete");
    f.ok(f.at_slot());
}
static J precise_anchor(){
    Fixture f({"sh000300"});
    auto anchor=f.item("sh000300",f.p,"100000000000.000000000001");
    auto trade=f.item("sh000300",f.d,"100000000001","102940");
    trade["previous_close"]="100000000000.000000000002";
    f.send(J::array({anchor,trade}));f.ok(f.run());
    return f.at_slot();
}

static void history(){
    using namespace chrono;
    vector<string> ids={"sh000300","sh000016","sh000905","sh000852","sz399006","sh000928","sh000932","sh000933",
                        "sh000012:lag1","sh000013:lag1","sh000022:lag1","sh000061:lag1"};
    Fixture f(ids);
    f.current=ms(f.d+"160000");
    f.bad(f.run("history",f.p));
    vector<string> days;
    for(string day=f.d;days.size()<254;day=prior(day))days.push_back(day);
    reverse(days.begin(),days.end());
    auto start=steady_clock::now();
    int n=0;
    for(auto& day:days){
        J items=J::array();
        for(auto& id:ids)items.push_back(f.item(id,day,to_string(1000+n)));
        if(day==f.d)items[0]["expires_ms"]=f.current+1;
        f.send(items);++n;
        if(n==40){f.ok(f.run());f.bad(f.run("history",day),"short_history");}
    }
    auto synced=f.run();f.ok(synced);
    auto loaded=steady_clock::now();
    auto result=f.run("history",f.d);f.ok(result);
    auto done=steady_clock::now();
    expect(result.at("rows").size()==252&&result.at("omitted").empty(),"window");
    expect(result.at("expires_ms")==f.current+1,"minimum across the included legs");
    int calls=0;
    auto expired=execute(f.root,"history",f.d,[&](){return f.current+(calls++>=2?1:0);});
    auto precise=precise_anchor();
    cout<<"expiry_at_readback="<<expired.at("status")<<" exact_anchor="<<precise.at("status")<<"\n";
    f.bad(expired,"expired");
    f.bad(precise,"base_conflict");
    calls=0;
    auto post=execute(f.root,"history",f.d,[&](){return f.current+(calls++>=4?1:0);});
    f.bad(post,"expired");
    expect(!parse(read_file(f.x/"out/history.json")).contains("rows"),"expired output removed");
    calls=0;
    auto back=execute(f.root,"history",f.d,[&](){return f.current-(calls++>=4?1:0);});
    f.bad(back,"clock_rollback");
    expect(result.at("rows")[0]["end"]==days[2]+"150000","first date");
    expect(result.at("rows")[251]["visible_ms"]==f.current,"visibility");
    for(int i=0;i<252;++i){
        auto& xs=result["rows"][i]["x"];
        expect(xs.size()==12,"width");
        expect(fabs(xs.at(0).get<double>()-1./(1001+i))<1e-14,"current");
        expect(fabs(xs.at(11).get<double>()-1./(1000+i))<1e-14,"lag");
    }
    struct rusage usage{};
    getrusage(RUSAGE_SELF,&usage);
    cout<<"synthetic 254x12 ingestion_ms="<<duration_cast<milliseconds>(loaded-start).count()
        <<" history_ms="<<duration_cast<milliseconds>(done-loaded).count()
        <<" rss_kib="<<usage.ru_maxrss<<" bytes="<<compact(result).size()<<"\n";
}
int main()try{
    lifecycle();intraday();errors();calendar_cases();handoff();catchup();history();
    cout<<ncheck<<" delivery checks\n";
}catch(const exception& e){cerr<<e.what()<<'\n';return 1;}
