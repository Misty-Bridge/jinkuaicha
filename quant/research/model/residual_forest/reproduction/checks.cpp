// Self-contained oracle. No fitted artifact or external Python installation required.
#include "forest.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <openssl/sha.h>

namespace {
using namespace rf21;
namespace fs=std::filesystem;
int checks=0;
void check(bool ok) {
    ++checks;
    if(!ok) throw std::runtime_error("property "+std::to_string(checks));
}
template<class F> void fails(F task) {
    try { task(); } catch(const std::invalid_argument&) {check(true);return;}
    check(false);
}
std::string pin(const std::string& text) {
    unsigned char md[32];
    if(!SHA256(reinterpret_cast<const unsigned char*>(text.data()),text.size(),md))
        throw std::runtime_error("SHA256");
    std::ostringstream s;
    for(unsigned i:md) s<<std::hex<<std::setw(2)<<std::setfill('0')<<i;
    return s.str();
}
struct Temporary {
    fs::path path;
    explicit Temporary() {
        auto name=std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        path=fs::temp_directory_path()/("rf21-test-"+name);
        if(!fs::create_directory(path)) throw std::runtime_error("existing test folder");
    }
    ~Temporary() {
        std::error_code ec;
        fs::remove(path/"synthetic.txt",ec);
        fs::remove(path,ec);
    }
    Forest read(const std::string& text,std::string digest={}) {
        auto p=path/"synthetic.txt";
        std::ofstream file(p,std::ios::binary);
        file<<text;
        file.close();
        check(bool(file));
        return Forest::load(p,digest.empty()?pin(text):digest);
    }
};
std::string example(){
    const auto a=targets(1.,1.),b=targets(-1.,1.);
    Tails c{};
    for(int i=0;i<36;++i) c[i]=(a[i]+b[i])/2.;
    std::ostringstream m;
    auto emit=[&](const auto& v){ for(double x:v) m<<' '<<x; m<<'\n'; };
    m<<"RF21 1 64 13 36 8 256 9 20261230 512\nGRID";
    emit(grid);
    m<<"MEAN";emit(c);
    for(int i=0;i<64;++i) {
        m<<"TREE "<<i<<" 3\nN 0 512 0 0.5 1 2\nL 1 256";emit(a);
        m<<"L 2 256";emit(b);
    }
    m<<"END\n";
    return m.str();
}
void model_test() {
    Temporary tmp;
    const auto rule=example();
    const auto model=tmp.read(rule);
    check(model.nodes()==192 && model.leaves()==128 && model.samples()==512);
    Vector x{};
    x[0]=std::nextafter(.5f,0.f);
    check(model.predict_features(x)==targets(1.,1.));
    x[0]=.5f;
    check(model.predict_features(x)==targets(1.,1.));
    x[0]=std::nextafter(.5f,1.f);
    check(model.predict_features(x)==targets(-1.,1.));
    x[0]=std::numeric_limits<float>::quiet_NaN();
    fails([&]{(void)model.predict_features(x);});
    check(model.unconditional()[0]==.5 && model.unconditional()[18]==.5);
    fails([&]{(void)tmp.read(rule,pin("wrong"));});
    fails([&]{(void)tmp.read(rule,"not-a-pin");});
    fails([&]{(void)tmp.read(rule+"unexpected");});
    fails([&]{(void)tmp.read(rule.substr(0,rule.size()-8));});
    auto bad=[&](const std::string& before,const std::string& after){
        std::string x=rule;
        auto p=x.find(before);
        check(p!=x.npos);
        x.replace(p,before.size(),after);
        fails([&]{(void)tmp.read(x);});
    };
    bad("RF21 1 64","RF21 1 63");
    bad("GRID 0 0.125","GRID 0 0.126");
    bad("TREE 0 3","TREE 1 3");
    bad("TREE 0 3","TREE 0 513");
    bad("N 0 512 0","N 0 512 13");
    bad("0.5 1 2","0.5 1 1");
    bad("0.5 1 2","0.5 0 1");
    bad("0.5 1 2","nan 1 2");
    bad("L 1 256","L 1 255");
    bad("L 1 256","L 1 257");
    bad("L 1 256 1 1","L 1 256 0 1");
    bad("L 1 256 1 1","L 1 256 1 1.1");
    bad("MEAN 0.5","MEAN 0.4");
}
void tails_test() {
    for(std::size_t i=0;i<grid.size();++i) for(int s:{1,-1}) {
        const int offset=s>0?0:18;
        auto v=targets(s*grid[i]*2.,2.);
        check(v[i+offset]==1.);
        if(i+1<grid.size()) check(v[i+1+offset]==0.);
        if(i==0) check(v[0]==1. && v[18]==1.);
        else check(v[i+(18-offset)]==0.);
        check(interpolate(v,s,grid[i])==1.);
        if(i+1<grid.size()) {
            auto z=(grid[i]+grid[i+1])/2.;
            check(interpolate(v,s,z)==.5);
            check(interpolate(v,s,grid[i+1])==0.);
        }
        check(interpolate(v,s,1.e9)==v[17+offset]);
        validate_tails(v);
    }
    check(targets(1,0)==targets(1,1));
    fails([]{(void)targets(0.,-1.);});
    fails([]{(void)targets(NAN,1.);});
    Tails p{};
    p[2]=5.e-13;
    validate_tails(p);
    check(p[2]==0.);
    p[3]=2.e-12;
    fails([&]{validate_tails(p);});
    p[3]=NAN;
    fails([&]{validate_tails(p);});
    fails([&]{(void)interpolate(p,0,1.);});
    fails([&]{(void)interpolate(p,1,-1.);});
    fails([&]{(void)interpolate(p,1,INFINITY);});
}
void fields_test() {
    Fields f{.25,2,3,-4,5,60,2,1.,1.,7,8};
    const Vector expected{0,.25f,float(std::log(3.)),3,-4,5,float(60./126.),2,0,0,0,7,8};
    check(features(f)==expected);
    f.q=2; f.cls=1.01;
    auto v=features(f);
    double d=1e4*std::log(1.01);
    check(v[0]==float(std::log(2.)) && v[1]==1 && v[8]==float(d) && v[9]==float(d/2) &&
          v[10]==float(std::abs(d)/2) && v[11]==3.5f && v[12]==4.f);
    for(auto field:{&Fields::q,&Fields::qh,&Fields::mae,&Fields::log_low,&Fields::log_high,
                    &Fields::cls,&Fields::anchor,&Fields::plus,&Fields::minus}) {
        auto invalid=f;
        invalid.*field=std::numeric_limits<double>::quiet_NaN();
        fails([&]{(void)features(invalid);});
    }
    for(int n:{59,127}) {auto invalid=f;invalid.q_n=n;fails([&]{(void)features(invalid);});}
    for(int lag:{0,6}) {auto invalid=f;invalid.lag=lag;fails([&]{(void)features(invalid);});}
    f.minus=std::numeric_limits<double>::max();
    fails([&]{(void)features(f);});
}
}
int main() try {
    model_test();tails_test();fields_test();
    std::cout<<"PASS "<<checks<<" synthetic assertions\n";
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
