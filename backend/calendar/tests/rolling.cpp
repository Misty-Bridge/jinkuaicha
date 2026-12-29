// Fictional closure dates. No network, no database, no generated operating calendar.
#include "registry.hpp"
#include <cstdlib>
#include "synthetic.hpp"
#include <iostream>
using namespace jkc::calendar;
using namespace std::chrono;
using std::string;
using synthetic::make;
using synthetic::fetched;
namespace {
int checks=0;
void check(bool ok,const char* message){require(ok,message);++checks;}
void rejected(const std::function<void()>& f,const char* reason) {
    try{f();}catch(const std::exception& e){check(reason==std::string_view(e.what()),e.what());return;}
    throw std::runtime_error("expected_rejection");
}
Raw replace(Raw data,const string& key,const string& replacement) {
    const auto i=data.body.find(key);
    require(i!=string::npos,"missing_sample");
    data.body.replace(i,key.size(),replacement);
    return data;
}
void test_offline_capture() {
    namespace fs=std::filesystem;
    char temp[]="/tmp/jkc-calendar-tests-XXXXXX";
    require(::mkdtemp(temp)!=nullptr,"calendar_temp");
    struct Cleanup {
        fs::path root;
        ~Cleanup() {std::error_code e;fs::remove_all(root,e);}
    } dir{temp};
    int calls=0;
    auto now=[] {return fetched;};
    auto feed=[&](int y,bool sh) {
        require(y==2028,"calendar_year");
        ++calls;
        return make(sh);
    };
    auto root=dir.root/"captured";
    const auto c=capture(root,2028,feed,now);
    check(c.at("state")=="candidate" && calls==2,"capture_pair");
    auto pin=c.at("version").get<string>();
    auto b=replay(root,root/"evidence",2028,pin,fetched);
    check(b.doc.at("days").size()==366 && b.doc.at("version")==pin,"capture_replay");
    rejected([&]{capture(root,2028,feed,now);},"calendar_capture_exists");
    check(calls==2,"duplicate_capture_has_no_requests");
    rejected([&]{capture(dir.root/"later",2029,feed,now);},"unsupported_year");
    check(calls==2,"future_request");
    auto bad=dir.root/"first";
    auto first_bad=[&](int year,bool sh){
        auto r=feed(year,sh); r.url=official_url(year,!sh);return r;
    };
    rejected([&]{capture(bad,2028,first_bad,now);},"source_identity");
    check(calls==3 && !fs::exists(bad/"calendar"),"bad_first_stops");
    bad=dir.root/"second";
    auto second_bad=[&](int,bool sh){
        ++calls;
        return make(sh,sh?0:1);
    };
    rejected([&]{capture(bad,2028,second_bad,now);},"calendar_disagreement");
    check(calls==5 && !fs::exists(bad/"calendar"),"different_days_not_published");
    auto late=[&](int year,bool sh){auto r=feed(year,sh);--r.fetched_ms;return r;};
    rejected([&]{capture(dir.root/"old",2028,late,now);},"source_time");
    check(calls==6,"stale_first_stops");
    auto sentinel=dir.root/"original";
    fs::create_directory(sentinel);
    fs::create_directory_symlink(sentinel,dir.root/"alias");
    rejected([&]{capture(dir.root/"alias",2028,feed,now);},"calendar_capture_exists");
    check(calls==6 && fs::is_empty(sentinel),"no_symlink_target_write");
}
}
int main(int argc,char**argv) {
    try {
        require(argc==1 || argc==2,"evidence_folder");
        test_offline_capture();
        auto sh=make(true),sz=make(false);
        auto v=reconcile(2028,sh,sz,fetched);
        auto dc=verify(v,2028,v.at("version").get<string>(),fetched);
        check(dc.days.size()==366,"leap_year");
        check(dc.session("2028-02-29")==true,"leap_day");
        check(dc.session("2028-01-03")==false && dc.session("2028-01-04")==true,"synthetic_reopen");
        check(dc.session("2028-02-06")==false,"synthetic_weekend");
        check(!dc.session("2029-01-01") && !dc.session("2028-02-30"),"unknown_date");
        for(auto d=as_day(2028);d<as_day(2029);d+=days(1)) {
            require(dc.session(ymd(d)).has_value(),"missing_day");
            if(weekday(d).iso_encoding()>5)require(dc.session(ymd(d))==false,"open_weekend");
        }
        rejected([&]{reconcile(2028,sh,make(false,1),fetched);},"calendar_disagreement");
        rejected([&]{reconcile(2028,replace(sh,"2028年","2027年"),sz,fetched);},"notice_year");
        rejected([&]{reconcile(2028,sh,replace(sz,"2028)","2027)"),fetched);},"notice_identity");
        rejected([&]{reconcile(2028,replace(sh,"星期六","星期日"),sz,fetched);},"weekday_mismatch");
        rejected([&]{reconcile(2028,replace(sh,"星期六","星期天"),sz,fetched);},"weekday_mismatch");
        rejected([&]{reconcile(2028,replace(sh,"1月1日","1月32日"),sz,fetched);},"day_number");
        rejected([&]{reconcile(2028,replace(sh,"另外，","另，"),sz,fetched);},"holiday_syntax");
        rejected([&]{reconcile(2028,sh,replace(sz,"January3rd","January3th"),fetched);},"holiday_syntax");
        rejected([&]{reconcile(2028,sh,replace(sz,"4.Labour Day","4.Missing"),fetched);},"holiday_syntax");
        rejected([&]{reconcile(2028,replace(sh,"相关公告","临时休市。相关公告"),sz,fetched);},"extra_holiday");
        rejected([&]{reconcile(2028,sh,replace(sz,"</body>","The market will close again.</body>"),fetched);},"extra_holiday");
        rejected([&]{reconcile(2028,replace(sh,"元旦：","元旦：元旦："),sz,fetched);},"notice_identity");
        rejected([&]{reconcile(2028,replace(sh,"<body>","<body>临时休市"),sz,fetched);},"extra_holiday");
        rejected([&]{reconcile(2028,replace(sh,"1月4日（星期二）","1月5日（星期三）"),sz,fetched);},"wrong_reopen");
        rejected([&]{reconcile(2028,sh,sz,fetched-1);},"verification_time");
        auto nofetch=sh;nofetch.url=official_url(2028,false);
        rejected([&]{reconcile(2028,nofetch,sz,fetched);},"source_identity");
        auto too_big=sh;too_big.body.resize(524289,'x');
        rejected([&]{reconcile(2028,too_big,sz,fetched);},"html_size");
        auto nested=sh;
        for(int i=0;i<105;++i) nested=replace(nested,"<body>","<body><div>");
        rejected([&]{reconcile(2028,nested,sz,fetched);},"html_limit");
        if (argc==2) {
            auto raw26=captured(argv[1],"sse-2026");
            auto raw27=captured(argv[1],"szse-2027");
            auto end=fetched;
            rejected([&]{reconcile(2026,raw26,raw27,end);},"source_identity");
            rejected([&]{parse(2026,true,replace(raw26,"元旦：","元旦：元旦："));},"day_number");
        }
        auto actual_clock=local_day(fetched);
        require(actual_clock>=as_day(2027,12) && actual_clock<as_day(2028),"mock_date");
        std::cout<<"PASS calendar checks="<<checks<<" synthetic_leap=366 future_fact=0\n";
    } catch(const std::exception& e) {
        std::cerr<<"failed after "<<checks<<" reason="<<e.what()<<"\n";return 1;
    }
}
