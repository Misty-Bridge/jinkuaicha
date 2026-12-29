#include "registry.hpp"
#include <cstdlib>
#include <iostream>
using namespace jkc::calendar;
int main(int argc,char**argv) {
    try {
        if (argc==2 && std::string_view(argv[1])=="--cycle") {
            auto status=configured_cycle();
            std::cout<<status.dump()<<'\n';
            return status.at("state")=="ready"?0:2;
        }
        if (argc==4 && std::string_view(argv[1])=="--capture") {
            const std::string_view y=argv[3];
            require(y.size()==4 && y.find_first_not_of("0123456789")==y.npos,"year");
            auto candidate=capture(argv[2],std::stoi(argv[3]),request,clock_ms);
            std::cout<<candidate.dump()<<'\n';
            return 0;
        }
        if (argc!=6) {
            std::cerr<<"jkc_calendar --verify|--preview|--fill-missing ROOT EVIDENCE YEAR VERSION\n"
                       "jkc_calendar --capture NEW_ABSOLUTE_DIRECTORY YEAR\n"
                       "jkc_calendar --cycle\n";
            return 2;
        }
        std::string_view year=argv[4],mode=argv[1];
        require(year.size()==4 && year.find_first_not_of("0123456789")==year.npos,"year");
        require(mode=="--verify" || mode=="--preview" || mode=="--fill-missing","mode");
        auto b=replay(argv[2],argv[3],std::stoi(argv[4]),argv[5],clock_ms());
        if (mode=="--verify") {std::cout<<b.doc.dump()<<'\n';return 0;}
        const char* env=std::getenv("JKC_CALENDAR_DATABASE_URL");
        require(env && *env,"missing_calendar_database");
        bool install=mode=="--fill-missing";
        if (install) {
            const auto* flag=std::getenv("JKC_CALENDAR_SYNC_ENABLED");
            require(flag && std::string_view(flag)=="1","disabled");
        }
        jkc::Pool db(env,1);
        auto result=inspect(db,b,clock_ms(),install);
        std::cout<<result.dump()<<'\n';
        return result.at("ready")==true?0:3;
    }catch(const jkc::DbError& e){
        auto code=e.sqlstate();
        if(code.size()!=5 || code.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ")!=code.npos)code="unknown";
        std::cerr<<Json{{"state","warning"},{"stage","calendar_database"},{"sqlstate",code}}.dump()<<'\n';
    }catch(const std::exception& e) {
        std::string code="calendar_unverified";
        for (std::string_view match:{"calendar_role","calendar_pinned_version","calendar_busy","calendar_conflict",
                "calendar_protected","calendar_readback","calendar_digest","not_available","disabled",
                "source_time","calendar_disagreement","calendar_unconfigured","missing_calendar_database",
                "calendar_path","calendar_capture_exists","unsupported_year","exchange_transport","exchange_content"})
            if (e.what()==match)code=match;
        if (std::string_view(e.what()).starts_with("exchange_http_")) code="exchange_http";
        std::cerr<<Json{{"state","warning"},{"stage",code}}.dump()<<'\n';
    }
    return 2;
}
