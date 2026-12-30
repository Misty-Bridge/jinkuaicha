// Independent oracle: enumerate binary assignments and test the original
// loss inequality. No budget recurrence, floor or optimized credit is used
// in the oracle. The tested implementation is called separately.
#include "study.hpp"
#include <array>
#include <bit>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace delayed;
using Labels=std::vector<Outcome>;
using Blocks=std::vector<std::string>;
using Pair=std::pair<int,Outcome>;
struct Counter {
    Count patterns{},paths{},batches{},completions{},pairs{},joint{},monotone{};
} count;
void check(bool ok,const char* reason) {if(!ok)throw std::logic_error(reason);}
Outcome decode(char x) {
    return x=='C'?Outcome::correct:x=='M'?Outcome::wrong:Outcome::unknown;
}
bool feasible(const std::vector<Pair>& prefix,int now,int delay,int extra,int r,
              bool settled=false) {
    int m=0,u=extra;
    for(auto& [when,outcome]:prefix) {
        if(outcome==Outcome::unknown || (!settled && (!delay || when+delay>now))) ++u;
        else if(outcome==Outcome::wrong)++m;
    }
    const int n=int(prefix.size())+extra;
    bool ok=true;
    for(unsigned choice=0;choice<(1u<<u);++choice) {
        const int errors=m+std::popcount(choice);
        if(20*errors-n>19*r)ok=false;
        ++count.completions;
    }
    return ok;
}
std::vector<int> greedy(const Blocks& days,int delay,int r) {
    std::vector<Pair> issued;
    std::vector<int> sizes;
    int now=0;
    for(auto& day:days) {
        ++now;
        int best=-1;
        for(int take=0;take<=int(day.size());++take)
            if(feasible(issued,now,delay,take,r))best=take;
        check(best>=0,"oracle prefix");
        sizes.push_back(best);
        for(int i=0;i<best;++i) issued.emplace_back(now,decode(day[i]));
    }
    return sizes;
}
int least(const Blocks& days,int delay,int total,bool hindsight) {
    for(int r=0;r<=total;++r) {
        std::vector<Pair> prefix;
        bool all=true;
        int now=0;
        for(auto& day:days) {
            ++now;
            for(auto x:day) prefix.emplace_back(now,decode(x));
            if(!feasible(prefix,now,delay,0,r,hindsight)) {all=false;break;}
        }
        if(all)return r;
    }
    throw std::logic_error("oracle capacity");
}
void pattern(const Blocks& days) {
    ++count.patterns;
    std::vector<Day> forecast;
    int n=0;
    for(auto& day:days) {
        Day d{int(forecast.size())+1,int(day.size()),{}};
        for(int i=0;i<int(day.size());++i)d.proposals.push_back({i+1,1,10.-i});
        forecast.push_back(d);
        n+=int(day.size());
    }
    auto label=[&](Key k){return decode(days.at(k.first-1).at(k.second-1));};
    Count last=0;
    for(int delay:{1,2,5,0}) {
        Parameters p{"short_panel",delay,unlimited};
        auto full=simulate(forecast,p,label);
        auto profile=requirement(forecast,full);
        check(profile.initial==least(days,delay,n,false),"minimum all");
        check(profile.minimum_post==least(days,delay,n,true),"minimum post");
        check(profile.initial>=last && profile.initial-profile.minimum_post<=profile.max_gap,"delay ordering");
        last=profile.initial;
        std::vector<int> previous(days.size());
        for(int r=0;r<=n+1;++r) {
            ++count.paths;
            auto oracle=greedy(days,delay,r);
            Ledger actual({"short_panel",delay,r});
            std::vector<Pair> published;
            for(int j=0;j<int(days.size());++j) {
                ++count.batches;
                Request req{j+1,j+1,{},{}};
                for(int i=0;i<int(days[j].size());++i)req.ranked.push_back(i+1);
                for(auto key:actual.due())req.receipts.push_back({key.first,key.second,label(key)});
                const auto result=actual.publish(req);
                check(result.taken==oracle[j],"greedy count");
                check(result.taken>=previous[j],"small-credit dominance");
                ++count.monotone;
                for(int i=0;i<oracle[j];++i) {
                    check(actual.answers().contains({j+1,i+1}),"prefix order");
                    published.emplace_back(j+1,decode(days[j][i]));
                    check(feasible(published,j+1,delay,0,r),"within-batch safety");
                }
                check(result.after.n==int(published.size()),"total");
                int c=0,m=0;
                for(auto [when,v]:published)if(delay && when+delay<=j+1) {
                    c+=v==Outcome::correct;
                    m+=v==Outcome::wrong;
                }
                check(result.after.c==c && result.after.m==m,"feedback");
            }
            check((actual.totals().n==n)==(r>=profile.initial),"sufficient and necessary");
            previous=std::move(oracle);
        }
    }
}
void all_patterns() {
    pattern({""});
    int strings=1;
    for(int n=1;n<=6;++n) {
        strings*=3;
        for(int z=0;z<strings;++z) {
            std::string marks;
            int a=z;
            for(int i=0;i<n;++i){marks.push_back("CMU"[a%3]);a/=3;}
            for(unsigned mask=0;mask<(1u<<(n-1));++mask) {
                Blocks days(1);
                for(int i=0;i<n;++i) {
                    if(i && (mask>>(i-1)&1))days.emplace_back();
                    days.back().push_back(marks[i]);
                }
                pattern(days);
            }
        }
    }
    pattern({"C","","M","","","C"});
    pattern({"","CU","","","","","CC",""});
}
Trace side(int mask,const Labels& labels) {
    Trace t;
    for(int i=0;i<int(labels.size());++i) if(mask>>i&1) {
        t.after_settlement.emplace(Key{1,i},labels[i]);
        ++t.final.n;
        t.final.c+=labels[i]==Outcome::correct;
        t.final.m+=labels[i]==Outcome::wrong;
    }
    return t;
}
void pair_tests() {
    for(int z=0;z<81;++z) {
        Labels v;
        int a=z,k=0;
        for(int j=0;j<4;++j) {
            auto x=decode("CMU"[a%3]); a/=3;
            k+=x==Outcome::unknown;v.push_back(x);
        }
        for(int left=0;left<16;++left)for(int right=0;right<16;++right) {
            const auto A=side(left,v),B=side(right,v);
            auto cmp=contrast(A,B);
            const Count na=A.final.n,nb=B.final.n;
            Count low=1000,high=-1000;long double al=2,ah=-2;
            for(int label=0;label<(1<<k);++label) {
                int i=0,ma=0,mb=0;
                for(int j=0;j<4;++j) {
                    const bool error=v[j]==Outcome::unknown?bool(label>>i++&1):v[j]==Outcome::wrong;
                    ma+=(left>>j&1)*error;mb+=(right>>j&1)*error;
                }
                const Count loss=20*ma+(4-na)-20*mb-(4-nb);
                low=std::min(low,loss);high=std::max(high,loss);
                if(na&&nb) {
                    const long double acc=(na-ma)*1.L/na-(nb-mb)*1.L/nb;
                    al=std::min(al,acc);ah=std::max(ah,acc);
                }
                ++count.joint;
            }
            check(cmp.lo_units==low && cmp.hi_units==high,"paired loss interval");
            if(na&&nb) check(std::abs(cmp.accuracy_lo.value()-al)<1.e-15L &&
                              std::abs(cmp.accuracy_hi.value()-ah)<1.e-15L,"paired accuracy interval");
            else check(!cmp.accuracy_lo && !cmp.accuracy_hi,"undefined no-answer accuracy");
            ++count.pairs;
        }
    }
}
}
int main() try {
    all_patterns();
    pair_tests();
    std::cout<<"PASS patterns="<<count.patterns<<" finite_paths="<<count.paths
             <<" batches="<<count.batches<<" completion_tests="<<count.completions
             <<" small_credit_checks="<<count.monotone<<" joint_pairs="<<count.pairs
             <<" joint_completions="<<count.joint<<'\n';
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
