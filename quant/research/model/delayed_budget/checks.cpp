#include "study.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>
using namespace delayed;
namespace {
int checks=0;
void check(bool x) {
    ++checks;
    if(!x)throw std::runtime_error("failed check "+std::to_string(checks));
}
template<class F> void rejected(const F& f) {
    try{f();}catch(const std::invalid_argument&){check(true);return;}
    check(false);
}
constexpr auto C=Outcome::correct,M=Outcome::wrong,U=Outcome::unknown;
void ledger_checks() {
    Parameters settings{"synthetic_session",2,3};
    Ledger a(settings);
    auto empty=a.seal();
    auto one=Request{1,20231228,{1,2,3,4},{}};
    auto first=a.publish(one);
    check(first.slots==3 && first.taken==3 && first.after==Totals{3,0,0});
    check(a.publish(one)==first && a.answers().size()==3);
    const auto checkpoint=a.seal();
    auto bytes=a.journal();
    auto copy=Ledger::restore(settings,bytes,checkpoint);
    check(copy.publish(one)==first && copy.seal().digest==checkpoint.digest);
    rejected([&]{Ledger::restore(settings,bytes,empty);});
    rejected([&]{Ledger::restore(settings,bytes+" ",checkpoint);});
    rejected([&]{Ledger::restore(settings,bytes.substr(0,bytes.size()-3),checkpoint);});
    rejected([&]{Ledger::restore({"another_epoch",2,3},bytes,checkpoint);});
    rejected([&]{Ledger::restore({"synthetic_session",1,3},bytes,checkpoint);});
    rejected([&]{Ledger::restore({"synthetic_session",2,20},bytes,checkpoint);});
    rejected([&]{Ledger::restore(settings,bytes,{2,checkpoint.digest});});
    auto invalid=[&](Request req) {
        auto was=a.journal();
        auto state=a.totals();
        auto book=a.answers();
        rejected([&]{a.publish(req);});
        check(was==a.journal() && state==a.totals() && book==a.answers());
    };
    invalid({1,20231228,{2,1,3,4},{}});
    invalid({3,20240102,{1},{}});
    invalid({2,20231227,{1},{}});
    invalid({2,20231228,{1},{}});
    invalid({2,20231229,{1,1},{}});
    invalid({2,20231229,{1},{{1,1,C}}});
    const Request blocked{2,20231229,{1,2},{}};
    check(!a.publish(blocked).taken && a.totals().n==3);
    check(a.due()==std::vector<Key>({{1,1},{1,2},{1,3}}));
    invalid({1,20231228,{1,2,3,4},{}});
    invalid({3,20240102,{1},{{1,4,C}}});
    invalid({3,20240102,{1},{{1,1,C},{1,2,M},{1,1,U}}});
    invalid({3,20240102,{1},{{1,1,C},{1,2,M},{1,3,Outcome::wait}}});
    Request day3{3,20240102,{5,6},{{1,2,M},{1,1,C},{1,1,C}}};
    auto third=a.publish(day3);
    check(third.due==3 && third.released_correct==1 && third.released_wrong==1 && third.closed_unknown==1);
    check(third.slots==1 && third.taken==1 && third.after==Totals{4,1,1});
    day3.receipts={{1,1,C},{1,2,M}};
    check(a.publish(day3)==third);
    invalid({4,20240103,{5},{{1,1,M}}});
    invalid({4,20240103,{5},{{1,3,C}}});
    invalid({4,20240103,{5},{{3,5,C}}});
    auto restored=Ledger::restore(settings,a.journal(),a.seal());
    auto repeat=Request{4,20240103,{1,5},{{1,1,C},{1,3,U}}};
    auto fourth=a.publish(repeat);
    check(fourth.taken==0 && fourth.released_correct==0 && restored.publish(repeat)==fourth);
    auto day5=Request{5,20240104,{1,5},{{3,5,C},{1,1,C}}};
    auto fifth=a.publish(day5);
    check(fifth.taken==1 && fifth.released_correct==1 && restored.publish(day5)==fifth);
    check(restored.journal()==a.journal() && restored.totals()==Totals{5,2,1});
    const auto after=a.seal();
    rejected([&]{Ledger::restore(settings,bytes,after);});
    auto changed=a.journal()+" ";
    rejected([&]{Ledger::restore(settings,changed,{5,sha256(changed)});});
    Ledger none({"strict",0,1});
    check(none.publish({1,1,{1,2},{}}).taken==1);
    rejected([&]{none.publish({2,2,{2},{{1,1,C}}});});
    check(none.publish({2,2,{2},{}}).taken==0);
    rejected([]{Ledger y({"",1,1});});
    rejected([]{Ledger y({"x",-1,1});});
    rejected([]{Ledger y({"x",1,-2});});
    rejected([]{Ledger y({"x",1,1,{20,20}});});
    rejected([]{Rate{}.credit(max_count+1);});
    check(Rate{}.credit(18)==18 && Rate{}.credit(19)==20 && Rate{}.credit(38)==40);
    check(Rate{2,3}.credit(3)==9 && Rate{1,2}.required(7,3)==1);
    check(Rate{}.slack(20,1900,1786)==0 && Rate{}.excess(114,1900)==380);
}
struct Synthetic {
    std::vector<Day> days;
    std::map<Key,Outcome> final;
    Synthetic(std::vector<std::string> rows,int gap=1) {
        for(const auto& row:rows) {
            if(!days.empty())for(int i=1;i<gap;++i)days.push_back({int(days.size()+1),0,{}});
            int ordinal=days.size()+1;
            Day d{ordinal,Count(row.size()),{}};
            for(int i=0;i<int(row.size());++i) {
                final.emplace(Key{ordinal,i+1},row[i]=='C'?C:row[i]=='M'?M:U);
                d.proposals.push_back({i+1,1,100.-i});
            }
            days.push_back(d);
        }
    }
    Trace run(int r,int delay=1)const {
        return simulate(days,{"test_case",delay,r},[&](Key k){return final.at(k);});
    }
};
void scenarios() {
    Synthetic same({std::string(23,'C'),"",std::string(23,'C')});
    auto full=same.run(unlimited),limited=same.run(20);
    check(full.final==Totals{46,46,0});
    check(limited.steps[0].taken==20 && limited.steps[1].taken==0 && limited.steps[2].taken==21);
    check(limited.final.n==41 && limited.steps.back().after.c==20 && limited.final.c==41);
    auto req=requirement(same.days,full);
    check(req.initial==23 && req.minimum_post==0 && req.max_gap==24);
    Synthetic mistakes({std::string(25,'M'),"C","CC"});
    auto shut=mistakes.run(20);
    check(shut.final==Totals{20,0,20} && shut.steps[1].slots==0);
    check(mistakes.run(0).final.n==0 && mistakes.run(100).final.n==28);
    auto held=mistakes.run(20,5);
    check(held.steps.back().after==Totals{20,0,0} && held.final==Totals{20,0,20});
    Synthetic unresolved({"U","C","C"});
    check(unresolved.run(1).final==Totals{1,0,0});
    check(unresolved.run(2,0).final==Totals{2,1,0});
    Synthetic none({"","",""});
    auto blank=none.run(0);
    check(blank.final.n==0 && !contrast(blank,blank).accuracy_lo);
    check(requirement(none.days,blank).initial==0);
    std::vector<std::string> reversal={std::string(19,'C'),"C"+std::string(19,'M'),"MC","C","C","C"};
    for(int gap:{1,5}) {
        Synthetic q(reversal,gap);
        auto a=q.run(18,gap),b=q.run(19,gap);
        check(a.final==Totals{41,23,18} && b.final==Totals{40,20,20});
        check(a.steps[2*gap].slots==2 && b.steps[2*gap].slots==1);
        check(a.steps[3*gap].slots==1 && b.steps[3*gap].slots==0);
        check(q.run(20,gap).final.n<=44);
    }
    std::vector<std::string> grid(26,"C");
    grid[0]="CCMMM";grid[18]="CMM";grid[19]="MC";
    Synthetic u(grid);
    check(u.run(1).final.n==27 && u.run(5).final.n==26);
    std::vector<std::string> late(11,"");
    late[0]="C";late[1]="M";late[5]="C";late[10]="C";
    Synthetic v(late);
    check(v.run(1,1).final.n==2 && v.run(1,5).final.n==3);
    check(requirement(v.days,v.run(unlimited,1)).initial<=requirement(v.days,v.run(unlimited,5)).initial);
    std::cout<<"delay reversal r=1, d=1 -> 2, d=5 -> 3\n";
    std::cout<<"reversal r=18 -> 41, r=19 -> 40; r=1 -> 27, r=5 -> 26\n";
}
void policies() {
    check(!proposes(Policy::z,1,2.) && proposes(Policy::z,1,std::nextafter(2.,3.)));
    check(proposes(Policy::tail,-1,.05) && !proposes(Policy::mix,1,std::nextafter(.05,1.)));
    check(!proposes(Policy::z,0,3.) && !proposes(Policy::mix,0,0.));
    rejected([]{proposes(Policy::z,1,NAN);});
    rejected([]{proposes(Policy::mix,1,1.1);});
    rejected([]{proposes(Policy::z,2,3.);});
    Day a{1,3,{{3,1,2.5},{2,-1,2.5},{9,1,10.}}};
    order(a,Policy::z);
    check(a.proposals[0].code==9 && a.proposals[1].code==2);
    Day b{1,3,{{3,1,.05},{2,-1,.05},{9,1,.01}}};
    order(b,Policy::mix);
    check(b.proposals[0].code==9 && b.proposals[1].code==2);
}
}
int main() try {
    ledger_checks();scenarios();policies();
    std::cout<<"PASS "<<checks<<" checks\n";
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
