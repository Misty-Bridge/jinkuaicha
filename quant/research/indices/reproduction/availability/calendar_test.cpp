#include "../cross.hpp"
#include "../index.hpp"
#include <iostream>

using namespace idx::cross;
using idx::civil_day;
using idx::utc;

static int checks=0;

static void require(bool ok) {
    if(!ok)throw std::runtime_error("calendar check "+std::to_string(checks+1));
    ++checks;
}

static void invalid(auto fn) {
    try{fn();}catch(const std::invalid_argument&){require(true);return;}
    require(false);
}

int main()try {
    const auto hk=Venue::HK,us=Venue::US,fx=Venue::H10;
    const auto sh="Asia/Shanghai",ny="America/New_York";
    invalid([&]{utc("2026-03-08","02:01",ny);});
    invalid([&]{utc("2026-11-01","01:59",ny);});
    invalid([&]{utc("2026-02-29","00:00",sh);});
    invalid([&]{utc("2017-12-31","23:59",sh);});
    invalid([&]{utc("2028-01-01","01:01",sh);});
    invalid([&]{utc("2025-11-03","24:00",sh);});
    invalid([&]{utc("2025-11-03","15:60",sh);});
    invalid([&]{utc("2025-11-03","15:00","Asia/Unknown");});
    require(utc("2026-03-08","03:01",ny)-utc("2026-03-08","01:59",ny)==120);
    require(utc("2026-11-01","02:00",ny)-utc("2026-11-01","00:59",ny)==7260);
    require(!idx::cn_session(civil_day("2023-12-29")).has_value());
    require(!idx::cn_session(civil_day("2028-01-03")).has_value());
    require(!idx::cn_session(civil_day("2026-10-06")).value());
    require(idx::cn_session(civil_day("2026-10-08")).value());
    invalid([&]{scheduled(us,civil_day("2027-01-01"));});
    invalid([&]{timing(hk,civil_day("2024-09-06"));});
    require(date(latest(hk,civil_day("2024-09-09")).day)=="2024-09-05");
    require(date(latest(hk,civil_day("2025-12-24")).day)=="2025-12-24");
    require(date(latest(hk,civil_day("2025-12-26")).day)=="2025-12-24");
    require(date(latest(us,civil_day("2025-01-10")).day)=="2025-01-08");
    require(scheduled(fx,civil_day("2025-01-09"))==State::regular);
    require(scheduled(us,civil_day("2024-10-14"))==State::regular);
    require(scheduled(fx,civil_day("2024-10-14"))==State::closed);
    require(timing(fx,civil_day("2024-08-30")).public_proxy==utc("2024-09-03","16:15",ny));
    require(timing(us,civil_day("2024-07-03")).event==utc("2024-07-04","01:00",sh));
    require(timing(us,civil_day("2026-12-24")).event==utc("2026-12-25","02:00",sh));
    require(timing(hk,civil_day("2026-12-24")).eligible_proxy==utc("2026-12-24","12:15",sh));
    require(timing(hk,civil_day("2026-12-23")).eligible_proxy==utc("2026-12-23","16:15",sh));
    require(idx::cny(100,7,8)==87.5);
    invalid([&]{idx::cny(1,7,0);});
    invalid([&]{idx::cny(1,-1,7);});
    invalid([&]{idx::cny(1,NAN,1);});

    // Exhaust all previously archived domestic decision days. Never estimate
    // session status from missing bars. A later scheduled fixing must fail
    // its release test, even when its timestamp lies before the decision.
    int sessions=0;
    for(auto d=civil_day("2024-05-15");d<=civil_day("2026-12-25");d+=days{1}){
        if(!idx::cn_session(d).value())continue;
        ++sessions;
        auto cutoff=utc(date(d),"15:05",sh);
        for(auto venue:{us,hk,fx}){
            const auto s=latest(venue,d);
            require(s.state!=State::closed&&s.day<=d);
            require(s.event<=s.public_proxy&&s.public_proxy<=s.eligible_proxy);
            require(s.eligible_proxy<=cutoff);
            if(venue==fx)require(s.day<=d-days{10});
            if(venue==us)require(s.day<d);
            if(venue==hk)require(s.day<d||s.state==State::half);
            auto next=s.day+days{1};
            while(scheduled(venue,next)==State::closed)next+=days{1};
            require(timing(venue,next).eligible_proxy>cutoff);
        }
    }
    require(sessions==638);
    std::cout<<checks<<" calendar checks, "<<sessions<<" sessions\n";
}catch(const std::exception& e){std::cerr<<e.what()<<"\n";return 1;}
