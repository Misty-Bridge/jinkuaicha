// Only run from a private Sandbox. No network or application DSN accepted.
#include "registry.hpp"
#include "synthetic.hpp"
#include <cstdlib>
#include <iostream>
#include <string_view>
using namespace jkc::calendar;
int main(int argc,char** argv) {
    try{
        require(argc==4,"test_args");
        std::string mode=argv[1],base=argv[2];
        require(base.starts_with("/tmp/jkc-qa-") && base.find('/',5)==base.npos &&
                base.find_first_not_of("_-/abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")==base.npos,
                "private_socket");
        jkc::Pool db("host="+base+" user=qa_calendar dbname=postgres port=25436 connect_timeout=3",1);
        if (mode=="synthetic") {
            const std::string_view operation=argv[3];
            require(operation=="preview" || operation=="apply","test_mode");
            const auto a=synthetic::make(true),b=synthetic::make(false);
            auto doc=reconcile(2028,a,b,synthetic::fetched);
            try {
                auto status=inspect(db,Bundle{doc,a,b},synthetic::fetched,operation=="apply");
                status.erase("preview");
                std::cout<<status.dump()<<'\n';
                return 0;
            } catch(const std::runtime_error& e) {
                for(std::string_view code:{"calendar_role","calendar_conflict","calendar_protected",
                                           "calendar_pinned_version","calendar_readback"})
                    if(code==e.what()) {
                        std::cout<<Json{{"refused",code}}.dump()<<'\n';
                        return 0;
                    }
                throw;
            }
        }
        int calls=0;
        auto simulated=Millis(1798571245000LL);
        auto status=cycle(db,base,[&](int year,bool sh){
            require(year==2027 && ++calls<=2,"unexpected_call");
            if (mode=="offline") throw std::runtime_error("exchange_transport");
            require(mode=="ok","unexpected_request");
            auto src=captured(argv[3],sh?"sse-2027":"szse-2027");
            src.fetched_ms=simulated;
            return src;
        },[&]{return simulated;});
        status["test_fetches"]=calls;
        std::cout<<status.dump()<<'\n';
        return 0;
    }catch(...){std::cerr<<"isolated test input failed\n";return 1;}
}
