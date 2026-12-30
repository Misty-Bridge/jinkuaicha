#include "report.hpp"
#include <random>
using namespace crossed;

void selection_cases() {
    std::vector<Record> d(8);
    Sample v;
    int code=101;
    for (auto& x : d) {
        x.code=code++;
        x.s0=x.s1=1; x.z0=x.z0_alt=x.z1=2.;
        x.paired=x.eligible=true;
        v.push_back(&x);
    }
    d[0].s0=0; d[1].s1=0; d[2].eligible=false;
    d[7].z1=std::nextafter(2.,3.);
    d[6].z1=2.1;
    std::reverse(v.begin(),v.end());
    choose(v,1);
    check(d[3].chosen[1].n==5 && d[3].chosen[1].k==2 && d[3].chosen[1].w0 &&
          d[4].chosen[1].w0 && !d[5].chosen[1].w0 && d[6].chosen[1].w1 &&
          d[7].chosen[1].w1 && !d[5].chosen[1].w1,"tie and quota");
    d[3].paired=false;
    choose(v,0);
    for (auto x : v) check(x->chosen[0].n==4 && !x->chosen[0].match,"small board");
    check(ml08::selective::sign_decimal("1.00000000000000001","1")==1 &&
          ml08::selective::sign_decimal("001.20","1.2")==0,"decimal sign");
    choose({},0);
    Calc empty;
    check(!valid(empty.grid.observed()[6]),"empty calendar");
    Record z; z.original=z.eligible=z.paired=true; z.s0=0; z.s1=-1; z.y=0;
    empty.apply(z,0);
    check(empty.rates[9].n==0 && empty.rates[10].n==1 && empty.rates[11].right==0 &&
          empty.rates[8].right==0 && empty.rates[8].parity==1,"flat truth");
    check(contribution(-1,1,1,1,0)[6]==0,"shared tie");
}
void exhaustive() {
    // Compare algebraic contributions to full enumeration of all shared
    // truth assignments on 4 rows. The four masks cover overlap and swaps.
    I cases=0,completions=0,strict=0;
    for (int signs=0;signs<256;++signs) for (int pattern=0;pattern<256;++pattern) {
        Grid g;
        int s0[4],s1[4],truth[4],states=1;
        constexpr int w0[]={1,1,0,0}, w1[]={0,1,1,0};
        for (int i=0;i<4;++i) {
            s0[i]=((signs>>(i*2))&1)?1:-1;
            s1[i]=((signs>>(i*2+1))&1)?1:-1;
            int type=(pattern>>(2*i))&3;
            if (type==3) states*=3;
            truth[i]=type==3?9:type-1;
            g.add(s0[i],s1[i],Chosen{5,2,true,bool(w0[i]),bool(w1[i]),bool(w0[i])},truth[i]);
        }
        Vector<I> lo,hi;
        lo.fill(1000); hi.fill(-1000);
        for (int j=0;j<states;++j) {
            int values=j;
            I c00=0,c01=0,c10=0,c11=0;
            for (int i=0;i<4;++i) {
                int y=truth[i];
                if (y==9) { y=values%3-1; values/=3; }
                c00+=w0[i]*(y==s0[i]); c10+=w0[i]*(y==s1[i]);
                c01+=w1[i]*(y==s0[i]); c11+=w1[i]*(y==s1[i]);
            }
            Vector<I> a{2*c00,2*c10,2*c01,2*c11,
                        c10-c00+c11-c01,c01-c00+c11-c10,2*(c11-c00),
                        2*(c10-c00),2*(c11-c10),2*(c01-c00),2*(c11-c01)};
            for (std::size_t t=0;t<names.size();++t) {
                lo[t]=std::min(lo[t],a[t]); hi[t]=std::max(hi[t],a[t]);
            }
            ++completions;
        }
        check(lo==g.lower && hi==g.upper,"shared extrema");
        strict+=lo[6]>lo[4]+lo[5] || hi[6]<hi[4]+hi[5];
        ++cases;
    }
    check(strict>0,"dependent bounds example");
    std::cout << cases << " cases, " << completions << " joint assignments, "
              << strict << " strict joint intervals\n";
}
int main() {
    selection_cases(); exhaustive();
    std::cout << "PASS crossed selection and bounds\n";
}
