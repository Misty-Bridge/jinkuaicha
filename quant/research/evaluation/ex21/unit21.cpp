#include "scores.hpp"

int main() try{
    using namespace ext;
    // No future error may be used, even if it is physically present on the tape.
    Window tape;
    auto base=to_day(20230101);
    for(int i=0;i<140;++i){
        int d=date(base+days(i));
        tape.items.push_back({d,visible(d),double(i),1.});
    }
    auto before=tape.advance(date(base+days(60)),60,at(date(base)),at(date(base+days(59))),visible(date(base+days(59))));
    need(before.size()==60&&before.back().e==59,"no next-day leakage");
    tape.items[60].e=1e30;
    need(tail(before,1,60)==1./62.,"future shock");
    auto after=tape.advance(date(base+days(61)),61,at(date(base)),at(date(base+days(60))),visible(date(base+days(60))));
    need(tail(after,1,60)==2./63.,"next disclosure");
    auto rolling=tape.advance(date(base+days(139)),126,at(date(base+days(13))),at(date(base+days(138))),visible(date(base+days(138))));
    need(rolling.front().e==13&&rolling.back().e==138,"rolling 126");
    vector<Err> obs(98,{20230101,20230102080000,0,0});
    for(int i=0;i<4;++i){obs[i].e=2.;obs[i+4].e=-2.;}
    for(int side:{1,-1}){
        need(tail(obs,side,2.)==.05&&tail(obs,side,nextafter(2.,3.))==.01,"inclusive boundaries");
    }
    auto hist=empirical(obs,1.);
    need(hist[0]==94./98.&&hist[18]==94./98.&&hist[8]==4./98.&&hist[26]==4./98.,"zero counted on both sides");
    Prob p;
    for(int i=0;i<36;++i)p[i]=(i<18?.75:.5)-.01*(i%18);
    need(!monotone(p),"grid sequence");
    for(int sign:{1,-1}){
        int offset=sign>0?0:18;
        for(int k=0;k<18;++k){
            need(interpolate(p,sign,grid[k])==p[k+offset],"grid knot");
            if(!k)continue;
            double m=.5*(grid[k-1]+grid[k]);
            need(abs(interpolate(p,sign,m)-.5*(p[k-1+offset]+p[k+offset]))<1e-15,"segment midpoint");
        }
        need(interpolate(p,sign,640.)==p[offset+17],"terminal clipping");
    }
    need(scale(0.)==1.&&scale(.99)==1.&&scale(1.)==1.,"scale floor");
    need(original::sign_decimal("1.00","1")==0&&original::sign_decimal("1.00000000000000001","1")==1,"decimal sign");
    cout<<"strict lag, disclosure, 126, 60, equality, 0.05, both tails, interpolation, zero, decimal sign: OK\n";
    return 0;
}catch(const std::exception& e){
    std::cerr<<e.what()<<'\n';return 1;
}
