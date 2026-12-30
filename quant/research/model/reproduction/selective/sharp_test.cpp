#include "sharp.hpp"
#include <bit>
#include <chrono>
#include <iostream>
#include <random>
#include <set>
#include <string>
using namespace ml08::sharp;
namespace {
using Rows=std::vector<Row>;
using U=unsigned;
std::uint64_t cases=0,assignments=0;
void assert_case(bool ok,const char* what){if(!ok)throw std::runtime_error(what);}
int bits(U m){return std::popcount(m);}
int power(int a,int n){int z=1;while(n-->0)z*=a;return z;}
template<class F> U mask(const Rows& rows,F property){
    U z=0;for(U i=0;i<rows.size();++i)if(property(rows[i]))z|=1U<<i;return z;
}
U pack(const std::vector<unsigned char>& flags){
    U z=0;for(U i=0;i<flags.size();++i)if(flags[i])z|=1U<<i;return z;
}
void extend(Range& r,int v){r={std::min(v,r.low),std::max(v,r.high)};}
struct Possible {
    U all=0,any=0,at_lower=0;
    std::set<U> selections;
    explicit Possible(const Rows& r,int k){
        // Independent brute force, all 2^n endpoint realizations. Ties sort
        // by the ordinary tuple (negative score, positive six-digit code).
        all=(1U<<r.size())-1;
        for(U use_upper=0;use_upper<(1U<<r.size());++use_upper){
            std::vector<std::pair<std::pair<double,int>,U>> keys;
            for(U i=0;i<r.size();++i){
                double a=(use_upper>>i)&1?r[i].upper:r[i].lower;
                keys.push_back({{-a,r[i].code},i});
            }
            std::sort(keys.begin(),keys.end());
            U s=0;for(int j=0;j<k;++j)s|=1U<<keys[j].second;
            selections.insert(s);all&=s;any|=s;
            if(!use_upper)at_lower=s;
        }
    }
};
void one(const Rows& r,int k,const Possible& possible){
    const auto got=evaluate(r,k);
    ++cases;
    U base=mask(r,[](const Row& a){return a.base;});
    U ties=mask(r,[](const Row& a){return a.sign==0;});
    U must=mask(r,[](const Row& a){return a.lower>0;});
    U may=mask(r,[](const Row& a){return a.upper>0;});
    U missing=mask(r,[](const Row& a){return a.loss<0;});
    U wrong=mask(r,[](const Row& a){return a.loss==1;});
    assert_case(pack(got.forced)==possible.all&&pack(got.possible)==possible.any&&
            pack(got.at_lower)==possible.at_lower,"forced/possible");
    assert_case(got.must_answer==bits(must)&&got.may_answer==bits(may)&&
        got.missing==bits(missing)&&got.missing_parity==bits(ties&missing),"answers");
    Range initial{100,-100},B=initial,L=initial,M=initial,P=initial;
    Range D=initial,C=initial,T=initial,A=initial;
    for(auto sel:possible.selections){
        extend(B,bits(base&sel));extend(L,bits(possible.at_lower&sel));
        extend(M,bits(must&sel));extend(P,bits(may&sel));
        for(U extra=missing;;extra=(extra-1)&missing){
            ++assignments;
            U loss=wrong|extra;
            int delta=bits(base&loss)-bits(sel&loss);
            extend(C,bits(sel&loss));extend(D,delta);
            if((loss&ties)==ties)extend(T,delta);
            if(sel==possible.at_lower)extend(A,delta);
            if(extra==0)break;
        }
    }
    assert_case(got.shared_base==B&&got.shared_lower==L&&got.shared_must==M&&got.shared_may==P,"overlap");
    assert_case(got.candidate_errors==C&&got.difference==D&&got.parity_difference==T&&got.at_lower_difference==A,"loss");
}
void reject(const Rows& r,int k){
    try{(void)evaluate(r,k);}catch(const std::invalid_argument&){return;}
    throw std::runtime_error("accepted malformed");
}
}
int main()try{
    auto t0=std::chrono::steady_clock::now();
    double l[]={-1,-1,-1,0,0,1},u[]={-1,0,1,0,1,1};
    for(int n=0;n<=4;++n){
        Rows r(n);
        for(int box=0;box<power(6,n);++box){
            int v=box;
            for(int i=0;i<n;++i){
                int b=v%6;v/=6;r[i]={100001+2*(n-i),l[b],u[b],false,i%2?-1:1,0};
            }
            for(int k=0;k<=n;++k){
                Possible p(r,k);
                for(U base=0;base<(1U<<n);++base)if(bits(base)==k){
                    for(int j=0;j<n;++j)r[j].base=(base>>j)&1;
                    for(int labels=0;labels<power(3,n);++labels){
                        int y=labels;
                        for(auto&a:r){a.loss=y%3-1;y/=3;}
                        one(r,k,p);
                    }
                }
            }
        }
        std::cout<<"n="<<n<<" cumulative_cases="<<cases<<" mask_label_pairs="<<assignments<<'\n';
    }
    for(int box=0;box<power(6,5);++box){
        Rows r(5);
        int v=box;
        for(int i=0;i<5;++i){
            int b=v%6;v/=6;
            int sign=u[b]<=0&&i%2==0?0:-1;
            r[i]={100001+i,l[b],u[b],false,sign,-1};
        }
        Possible p(r,4);
        for(int out=0;out<5;++out){
            for(int i=0;i<5;++i)r[i].base=i!=out;
            one(r,4,p);
        }
    }
    std::mt19937 gen(20261230);
    for(int run=0;run<2000;++run){
        int n=5+int(gen()%5),k=n*80/100;
        Rows rows;
        for(int j=0;j<n;j++){
            double low=int(gen()%10)-6,high=low+int(gen()%5);
            if(gen()%7==0)high=std::nextafter(low,100.);
            int sign=high<=0&&gen()%3==0?0:gen()%2?-1:1;
            int loss=int(gen()%3)-1;
            if(sign==0&&loss==0)loss=1;
            rows.push_back({500101+j,low,high,j<k,sign,loss});
        }
        std::shuffle(rows.begin(),rows.end(),gen);
        one(rows,k,Possible(rows,k));
    }
    reject({{0,2,1,true,-1,1}},1);
    reject({{0,0,NAN,true,1,1}},1);
    reject({{0,0,0,true,0,0}},1);
    reject({{0,0,1,true,0,1}},1);
    reject({{0,0,0,true,1,1},{0,0,1,false,1,1}},1);
    reject({{0,0,0,true,1,-2}},1);
    reject({{0,0,0,true,1,1}},0);
    reject({},1);
    auto elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count();
    std::cout<<"pass cases="<<cases<<" mask_label_pairs="<<assignments<<" rejected=8 seconds="<<elapsed<<'\n';
}catch(const std::exception& e){std::cerr<<"case="<<cases<<" error="<<e.what()<<'\n';return 1;}
