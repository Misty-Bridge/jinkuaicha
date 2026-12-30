/* Blinded diagnostics only. Reuse the frozen cut generator on given weights.
   Do not fit any statistical model or reconstruct the main release version. */
#include "../model.cpp"
#include "adaptive.hpp"
#include <fstream>
#include <iostream>
#include <set>
using namespace ml08;
int main(int argc,char**argv)try{
    if(argc!=3)return 2;
    std::ofstream cuts(argv[1]),vertices(argv[2]);
    if(!cuts||!vertices)throw std::runtime_error("audit output");
    cuts<<std::setprecision(17);
    vertices<<std::setprecision(17);
    std::cout<<std::setprecision(17)
        <<"id,p,pairs,v,inner_lo,inner_hi,pool_lo,pool_hi,old_lo,old_hi,ad_lo,ad_hi,joint_lo,joint_hi,raw_lo,raw_hi,rows,active,old_impossible\n";
    std::string id;
    std::set<std::string> ids;
    while(std::cin>>id){
        int n,p;Clock t;
        double H,d,s,v,lo,hi,il,ih;
        if(!(std::cin>>n>>p>>t>>H>>d>>s>>v>>lo>>hi>>il>>ih)||p<1||p>512||n<126||n>252||!ids.insert(id).second)
            throw std::runtime_error("invalid input");
        V w(p),a(p);
        for(auto&x:w)std::cin>>x;
        for(auto&x:a)std::cin>>x;
        std::vector<Row> rows(n);
        for(auto& row:rows){
            std::cin>>row.end>>row.visible>>row.y;
            row.x.resize(p);for(auto&x:row.x)std::cin>>x;
            if(row.end>row.visible||row.visible>t||!valid(row.x))throw std::runtime_error("history");
        }
        if(!std::cin||!valid(a)||!valid(w))throw std::runtime_error("shape");
        const auto [l,h]=std::minmax_element(a.begin(),a.end());
        Data z(rows);
        D weights=vec(w);
        D gradient=2*(z.H*weights-z.b);
        const double gap=std::max(0.,gradient.dot(weights)-gradient.minCoeff());
        const auto cls=measure(z,weights,gap);
        if(cls.status!="ok")throw std::runtime_error("invalid weights");
        for(int k:{8,16,32,64}){
            Week wk;wk.cls=cls;wk.release=t;wk.until=t+1;wk.version="diagnostic-only";
            bounds(wk,z,k);
            auto orig=predict(wk,t,a,H,d,s);
            if(orig.status!="approx"||std::abs(orig.cls-v)>1.e-14*std::max(1.,v)||
                (k==32&&(orig.lo!=lo||orig.hi!=hi||orig.inner_lo!=il||orig.inner_hi!=ih)))
                throw std::runtime_error(id+" nonmatching original endpoints");
            auto one=selective::adaptive(wk,a,H,d,s,orig);
            if(one.status!="ok")throw std::runtime_error(id+" "+one.status);
            int impossible=0;
            for(auto&row:wk.outer){
                if(-*std::min_element(row.begin(),row.end())>=*h-*l)++impossible;
                if(k==32){
                    cuts<<id;
                    for(double x:row)cuts<<' '<<x;
                    cuts<<'\n';
                }
            }
            if(k==32){
                auto dot=[&](const V& x){return std::inner_product(x.begin(),x.end(),a.begin(),0.);};
                auto [it1,it2]=std::minmax_element(wk.inner.begin(),wk.inner.end(),[&](auto& x,auto& y){return dot(x)<dot(y);});
                for(auto [name,it]:{std::make_pair("min",it1),std::make_pair("max",it2)}){
                    vertices<<id<<' '<<name;
                    for(double x:*it)vertices<<' '<<x;
                    vertices<<'\n';
                }
            }
            std::cout<<id<<','<<p<<','<<k<<','<<orig.cls<<','<<orig.inner_lo<<','<<orig.inner_hi
             <<','<<one.pool_lo<<','<<one.pool_hi<<','<<orig.lo<<','<<orig.hi<<','<<one.lo<<','<<one.hi
             <<','<<one.joint_lo<<','<<one.joint_hi<<','<<one.lo_return<<','<<one.hi_return<<','<<wk.outer.size()
             <<','<<one.rows<<','<<impossible<<'\n';
        }
    }
    return !cuts||!vertices||!std::cout||!std::cin.eof()||ids.empty();
}catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 2;}
