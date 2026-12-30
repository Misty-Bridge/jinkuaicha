// Frozen V3-S directional threshold. This program has no label or event arguments.
#include "io.hpp"

namespace replay {
struct Value {
    bool ok=false;
    double Z=NA;
};
struct Pick {string code;int n,rank;Value value;};
struct Policy {
    map<pair<int,string>,Value> point;
    map<tuple<int,string,string>,vector<Pick>> panels;
    void load(File& choices) {
        while(choices.next()){
            int d=stoi(choices["date"]);
            check(d>=20240101&&d<=20241231,"holdout");
            bool ok=choices["status"]=="eligible";
            double gap=choices.value("m");
            check(!ok||(isfinite(gap)&&gap>=0.),"gap domain");
            check(point.emplace(make_pair(d,choices["code"]),Value{ok,gap}).second,"duplicate choice");
        }
    }
    set<pair<int,string>> complete;
    void add(File& forecast){
        while(forecast.next()){
            int d=stoi(forecast["date"]);
            if(d<20240101)continue;
            auto k=make_pair(d,forecast["code"]);
            auto& c=point.at(k);
            check(complete.insert(k).second,"duplicate model key");
            if(c.ok) {
                auto q=forecast.value("q");
                check(q>=0&&isfinite(q),"unavailable history");
                c.Z=c.Z/max(q,1.);
            }
        }
    }
    void apply(File& order,ostream& dest){
        check(complete.size()==point.size(),"incomplete forecast ledger");
        while(order.next()){
            int d=stoi(order["date"]);
            auto c=order["code"];
            auto v=point.at({d,c});
            check((stoi(order["rank_s0"])>0)==v.ok,"baseline mismatch");
            panels[{d,order["board"],order["scope"]}].push_back({c,stoi(order["n"]),stoi(order["rank_s0"]),v});
        }
        dest<<"date,board,scope,code,z,eligible_n,actual,z_k,s0_matched,z_selected\n";
        for(auto& [where,rows]:panels){
            auto [d,b,s]=where;
            int count=0,k=0;
            for(auto& r:rows){count+=r.value.ok;k+=r.value.ok&&r.value.Z>2.;}
            check(count==rows.front().n,"eligibility count");
            if(count<5)k=0;
            int baseline=0,trial=0;
            for(auto& r:rows){
                bool actual=r.value.ok&&r.value.Z>2.;
                bool matched=r.rank>0&&r.rank<=k;
                baseline+=matched;trial+=actual&&count>=5;
                dest<<d<<','<<b<<','<<s<<','<<r.code<<','<<r.value.Z<<','<<count<<','<<actual
                    <<','<<k<<','<<matched<<','<<(actual&&count>=5)<<'\n';
            }
            check(k==trial&&k==baseline,"unmatched");
        }
    }
};
}
int main(int argc,char** argv) try{
    using namespace replay;
    check(argc>=5,"rule_s CHOICES RANKS OUTPUT ESTIMATES...");
    File c(argv[1]),r(argv[2]);
    Policy gate;gate.load(c);
    for(int i=4;i<argc;i++){File f(argv[i]);gate.add(f);}
    auto dest=output(argv[3]);gate.apply(r,dest);dest.close();return 0;
} catch(const std::exception& e){std::cerr<<"Z policy rejected: "<<e.what()<<'\n';return 1;}
