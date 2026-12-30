// Supplemental scores. Reads sealed price-free sidecars and original choices, never current labels.
#include "io.hpp"
int main(int argc,char** argv) try{
    using namespace replay;
    check(argc==5,"adapt_choose DIRECTORY QUOTES ORIGINAL OUTPUT");
    using Key=pair<int,string>;
    map<Key,string> market;
    map<Key,double> eligible;
    File q(argv[2]),original(argv[3]);
    while(q.next())if(!q["price"].empty())market[{stoi(q["date"]),q["code"]}]=q["price"];
    while(original.next())if(original["status"]=="eligible")
        eligible[{stoi(original["date"]),original["code"]}]=original.value("s0");
    File view(fs::path(argv[1])/"adaptive.csv"),archive(fs::path(argv[1])/"archive.csv");
    auto out=output(argv[4]);
    out<<"date,code,adaptive,joint,tail,tail_n,numerator,status\n";
    while(view.next()) {
        if(!isfinite(view.value("q")))continue;
        check(archive.next()&&view["date"]==archive["date"]&&view["code"]==archive["code"],"history keys");
        Key key{stoi(view["date"]),view["code"]};
        if(!eligible.contains(key))continue;
        auto price=market.at(key);
        auto s0=eligible.at(key);
        double v=double(rule::detail::decimal(view["cls"])),q0=view.value("q");
        auto z=rule::score(view["cls"],v,v,price,q0);
        check(z.status=="ok"&&abs(z.s0-s0)<1e-9,"margin changed");
        double adaptive=NA,joint=NA;
        if(view["status"]=="ok"){
            auto side=[&](const string& name){
                auto a=rule::score(view["cls"],view.value(name+"_lo"),view.value(name+"_hi"),price,q0);
                check(a.status=="ok"&&a.sign==z.sign,"invalid scaled score");return a.s1;
            };
            adaptive=side("adaptive");joint=side("joint");
        }
        auto xs=fields(archive["residuals"],';');
        check(xs.size()>=60&&xs.size()<=126&&xs.size()==stoul(archive["n"]),"tail size");
        int bad=0;V vals;
        for(auto& item:xs){
            double x=number(item);check(isfinite(x),"residual");
            vals.push_back(abs(x));
            bad+=z.sign>0?x>=z.m:z.sign<0?x<=-z.m:x!=0.;
        }
        check(rule::quantile(vals)==q0,"wrong history");
        double smoothed=double(1+bad)/(xs.size()+2);
        out<<view["date"]<<','<<view["code"]<<','<<adaptive<<','<<joint<<','<<smoothed<<','
           <<xs.size()<<','<<(1+bad)<<','<<view["status"]<<'\n';
    }
    check(!archive.next(),"unmatched tail rows");out.close();return 0;
}catch(const std::exception& e){
    std::cerr<<"supplement refused: "<<e.what()<<'\n';return 1;
}
