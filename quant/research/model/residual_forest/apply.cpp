#include "csv.hpp"
#include <iostream>
#include <set>

using namespace rf21;
using namespace rf21::io;
namespace {
void write(std::ostream& out,const Tails& p) {
    for(std::size_t i=0;i<p.size();++i) {
        if(i) out<<',';
        out<<p[i];
    }
    out<<'\n';
}
void run(const Forest& model,const fs::path& input,const fs::path& target) {
    require(!fs::exists(target),"refuse to replace output");
    fs::path tmp=target;
    tmp+=".partial";
    Csv src(input,{},true);
    auto out=output(tmp);
    out<<"date,code,status";
    for(int i=0;i<36;++i) out<<",p"<<i;
    out<<'\n';
    std::set<Clock> keys;
    std::size_t good=0;
    while(src.read()) {
        const int d=src.date();
        const auto id=src.id();
        require(keys.insert(Clock(d)*1000000+code(id)).second,"duplicate date and code");
        Str status;
        Vector x{};
        if(src.reason()!="ok") status="source_invalid";
        else {
            try {
                auto f=src.fields();
                if(f.q_n>=0 && f.q_n<60) status="history_short";
                else {x=features(f); status="ok";}
            } catch(const std::invalid_argument&) {status="feature_invalid";}
        }
        out<<d<<','<<id<<','<<status;
        if(status=="ok") {
            out<<',';
            write(out,model.predict_features(x));
            ++good;
        } else out<<std::string(36,',')<<'\n';
    }
    require(!keys.empty(),"empty forecast cohort");
    out.close();
    require(!fs::exists(target),"existing output");
    fs::rename(tmp,target);
    std::cerr<<"rows="<<keys.size()<<" scored="<<good<<'\n';
}
}
int main(int argc,char** argv) try {
    const bool mean=argc==4 && Str(argv[3])=="--mean";
    require(mean || argc==5,"rf21_apply MODEL SHA256 INPUT.csv OUTPUT.csv | MODEL SHA256 --mean");
    const auto model=Forest::load(argv[1],argv[2]);
    if(mean) {
        std::cout<<std::setprecision(17);
        write(std::cout,model.unconditional());
        require(bool(std::cout),"mean output");
    } else run(model,argv[3],argv[4]);
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
