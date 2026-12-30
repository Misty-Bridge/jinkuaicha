// Independent retrospective check. Money in integer CNY cents, no currency conversions.
// For <=10 top holdings and <=19 sections, count all assignments satisfying the
// reported caps. No sampling, no normalization, no prediction or training code.
#include <nlohmann/json.hpp>
#include <algorithm>
#include <bit>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using Json=nlohmann::json;
using Money=std::uint64_t;
using Count=std::uint64_t;
using Bits=unsigned;
void check(bool b) {if(!b)throw std::invalid_argument("invalid input");}
Money amount(const Json& v){
    check(v.is_number_integer()&&(v.is_number_unsigned()||v.get<long long>()>=0));
    const auto n=v.get<Money>();
    // Ten values of this size fit safely in int64. More than any source here.
    check(n<=900000000000000000ULL);
    return n;
}

Json calculate(const Json& x){
    check(x.is_object()&&x.size()==3);
    const auto& w=x.at("holdings_cents");
    const auto& caps=x.at("caps_cents");
    const auto& permit=x.at("allowed");
    check(w.is_array()&&caps.is_array()&&permit.is_array());
    check(!w.empty()&&w.size()<=10&&permit.size()==w.size()&&!caps.empty()&&caps.size()<=19);
    const Bits n=w.size(),s=caps.size(),states=1u<<n,full=states-1;
    std::vector<Money> value(n),capacity(s),sum(states);
    std::vector<Bits> eligible(s);
    for(Bits g=0;g<s;++g)capacity[g]=amount(caps[g]);
    for(Bits j=0;j<n;++j){
        value[j]=amount(w[j]);check(value[j]>0);
        auto mask=amount(permit[j]);check(mask>0&&mask<(1u<<s));
        for(Bits g=0;g<s;++g)if(mask&(1u<<g))eligible[g]|=1u<<j;
    }
    for(Bits m=1;m<states;++m)sum[m]=sum[m&(m-1)]+value[std::countr_zero(m)];
    // F[g,U] is the number of ways to place exactly U into sectors [0,g).
    // Worst case 19^10 assignments, well inside uint64_t. Each holding goes
    // into one sector only. The unreported holdings may absorb unused capacity.
    std::vector<std::vector<Count>> f(s+1,std::vector<Count>(states));
    f[0][0]=1;
    auto transitions=[&](Bits g,Bits used,auto visit){
        const Bits candidates=(full^used)&eligible[g];
        for(Bits take=candidates;;take=(take-1)&candidates){
            if(sum[take]<=capacity[g])visit(take,used|take);
            if(!take)break;
        }
    };
    for(Bits g=0;g<s;++g)
        for(Bits used=0;used<states;++used)if(f[g][used])
            transitions(g,used,[&](Bits,Bits end){f[g+1][end]+=f[g][used];});
    const Count solutions=f[s][full];
    if(!solutions)return Json{{"assignments",0}};
    // Reverse traverse only edges on some full feasible assignment. Extremes are
    // marginal, and in general need not be attained by the same assignment.
    std::vector<unsigned char> good(states),prior(states);
    good[full]=1;
    std::vector<Money> lo(s,std::numeric_limits<Money>::max()),hi(s);
    std::vector<Bits> possible(n);
    for(Bits k=s;k>0;--k){
        Bits g=k-1;
        std::fill(prior.begin(),prior.end(),0);
        for(Bits used=0;used<states;++used)if(f[g][used])
            transitions(g,used,[&](Bits take,Bits end){
                if(!good[end])return;
                prior[used]=1;
                lo[g]=std::min(lo[g],sum[take]);hi[g]=std::max(hi[g],sum[take]);
                for(Bits v=take;v;v&=v-1)possible[std::countr_zero(v)]|=1u<<g;
            });
        good.swap(prior);
    }
    check(good[0]&&std::all_of(possible.begin(),possible.end(),[](Bits x){return x!=0;}));
    return Json{{"assignments",solutions},{"possible",possible},{"min_cents",lo},{"max_cents",hi}};
}
}
int main()try{
    std::string line;
    while(std::getline(std::cin,line)){
        check(line.size()<=4096);
        auto result=calculate(Json::parse(line));
        std::cout<<result.dump()<<'\n';
    }
    check(std::cin.eof());return 0;
}catch(...){std::cerr<<"holding-bounds: rejected input\n";return 2;}
