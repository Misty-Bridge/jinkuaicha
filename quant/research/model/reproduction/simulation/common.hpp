#pragma once
#include "../model.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <iomanip>
#include <numeric>
#include <fstream>
#include <map>
#include <set>
#include <chrono>
#include <sstream>

using namespace ml08;
using Rows=std::vector<Row>;
using Cols=std::vector<int>;
inline void ensure(bool v,const std::string& m){if(!v)throw std::runtime_error(m);}
inline bool ok(const Fit& f){return f.status=="ok";}
inline double dot(const V&a,const V&b){
    ensure(a.size()==b.size(),"dimension");
    return std::inner_product(a.begin(),a.end(),b.begin(),0.);
}
inline Cols positive(const V& w){
    Cols ids;
    for(size_t i=0;i<w.size();++i)if(w[i]>1e-10)ids.push_back(i);
    return ids;
}
inline int groups_on(const Cols& groups,const Cols& active){
    std::set<int> have;
    for(int j:active)have.insert(groups.at(j));
    return have.size();
}
inline double maxdiff(const V&a,const V&b){
    ensure(a.size()==b.size(),"maxdiff");
    double m=0;
    for(size_t j=0;j<a.size();++j)m=std::max(m,std::abs(a[j]-b[j]));
    return m;
}
template<typename T>
std::string pack(const std::vector<T>& values){
    std::ostringstream s;s<<std::setprecision(17);
    for(size_t j=0;j<values.size();++j)s<<(j?" ":"")<<values[j];
    return s.str();
}
inline Rows read_rows(std::istream& f,int count,int p){
    Rows history;
    auto num=[&](){std::string s;ensure(bool(f>>s),"row");return std::stod(s);};
    for(int i=0;i<count;i++){
        Row r;ensure(bool(f>>r.end>>r.visible),"clock");r.y=num();r.x.resize(p);
        for(double& x:r.x)x=num();
        history.push_back(r);
    }
    return history;
}
inline Rows used_rows(const Rows& h,Clock t,int window=252){
    Rows rows;
    for(auto&r:h)if(r.end<=t)rows.push_back(r);
    if(int(rows.size())>window)rows.erase(rows.begin(),rows.end()-window);
    std::erase_if(rows,[&](const auto& r){
        return r.visible<r.end||r.visible>t||!std::isfinite(r.y)||std::abs(r.y)>1e4||
            std::any_of(r.x.begin(),r.x.end(),[](double x){return !std::isfinite(x)||std::abs(x)>=1e5;});
    });
    return rows;
}
inline double now_ms(){
    using namespace std::chrono;
    return duration<double,std::milli>(steady_clock::now().time_since_epoch()).count();
}
