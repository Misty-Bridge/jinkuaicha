#include "io.hpp"
#include "../cn_calendar.hpp"
#include <calendar_reader.hpp>
#include <iostream>

int main(int argc,char** argv)try{
    using namespace idx::delivery;
    namespace cal=jkc::calendar;
    using std::chrono::days;
    if(argc!=4)throw Block("index-calendar-check ROOT YYYY PIN");
    auto year=std::stoi(argv[2]);
    require(std::to_string(year)==argv[2],"year");
    auto schedule=cal::load(argv[1],year,argv[3],now());
    int count=0,compared=0,open=0;
    J mismatches=J::array(),examples=J::object();
    for(auto date=cal::as_day(year);date<cal::as_day(year+1);date+=days{1}){
        auto key=cal::ymd(date);
        auto value=schedule.session(key);
        require(value.has_value(),"missing");
        ++count;open+=int(*value);
        const auto baseline=idx::cn_session(date);
        if(baseline.has_value()){
            ++compared;
            if(*value!=*baseline)mismatches.push_back(key);
        }
        if((key>="2026-12-28"&&key<="2027-01-05")||(key>="2027-02-03"&&key<="2027-02-15"))
            examples[key]=*value;
    }
    J out={{"version",schedule.version},{"year",year},{"verified_ms",schedule.verified_ms},
           {"count",count},{"open",open},{"closed",count-open},{"compared",compared},
           {"mismatches",mismatches},{"examples",examples}};
    std::cout<<compact(out);
    return mismatches.empty()?0:3;
}catch(const std::exception& e){
    std::cerr<<e.what()<<"\n";return 2;
}
