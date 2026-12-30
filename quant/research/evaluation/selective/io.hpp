#pragma once

#include "index.hpp"
#include "model.hpp"
#include "selective.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// This is an offline scenario only. No release here certifies historical receipt.
namespace replay {
namespace fs = std::filesystem;
namespace rule = ml08::selective;
using namespace std;
using namespace std::chrono;
using ml08::Clock;
using ml08::NA;
using ml08::V;
using Day = sys_days;
using Fields = vector<string>;

inline void check(bool v,const string& reason) {
    if(!v)throw runtime_error(reason);
}
inline bool pos(double v) {return isfinite(v) && v>0;}
inline bool ret(double x) {return isfinite(x) && x>-1 && x<1e5;}
inline bool good(const V& v) {
    return !v.empty() && all_of(v.begin(),v.end(),ret);
}
inline bool code6(const string& s) {
    return s.size()==6&&s.find_first_not_of("0123456789")==string::npos;
}
inline double number(const string& s) {
    if(s.empty()||s=="nan")return NA;
    double x;
    auto [ptr,err]=from_chars(s.data(),s.data()+s.size(),x);
    check(err==errc{} && ptr==s.data()+s.size() && isfinite(x),"illegal float");
    return x;
}
inline string precise(double x) {
    if(!isfinite(x))return "nan";
    char tmp[512];
    auto [p,e]=to_chars(tmp,tmp+sizeof(tmp),x,chars_format::fixed);
    check(e==errc{},"serialization");
    return {tmp,p};
}
inline Fields fields(string s, char delimiter=',') {
    if(!s.empty()&&s.back()=='\r')s.pop_back();
    Fields out;
    for(size_t j=0;;) {
        auto k=s.find(delimiter,j);
        out.emplace_back(s.substr(j,k-j));
        if(k==string::npos)return out;
        j=k+1;
    }
}
struct File {
    ifstream f;
    Fields cols;
    map<string,size_t> idx;
    Fields row;
    explicit File(const fs::path& path):f(path) {
        string s;
        check(bool(getline(f,s)),"missing input: "+path.string());
        cols=fields(s);
        for(size_t i=0;i<cols.size();++i)
            check(!cols[i].empty()&&idx.emplace(cols[i],i).second,"bad column");
    }
    bool next() {
        string s;
        if(!getline(f,s)) {
            check(f.eof(),"short read");return false;
        }
        row=fields(s);
        check(row.size()==cols.size(),"wrong number of fields");
        return true;
    }
    const string& operator[](const string& name) const {return row.at(idx.at(name));}
    double value(const string& k) const {return number((*this)[k]);}
};
inline ofstream output(const fs::path& p) {
    check(!fs::exists(p),"refusing to replace output "+p.string());
    ofstream f;
    f.exceptions(ios::badbit|ios::failbit);
    f.open(p);
    f<<setprecision(17);
    return f;
}
inline int date(Day t) {
    year_month_day y(t);
    return int(y.year())*10000+int(unsigned(y.month()))*100+int(unsigned(y.day()));
}
inline Clock stamp(Day t,int hhmmss) {return Clock(date(t))*1000000+hhmmss;}
inline Day sunday(Day d) {return d-days(weekday(d).c_encoding());}
inline double scalar(const V& w,const V& a) {
    check(w.size()==a.size(),"inconsistent dimensions");
    return inner_product(w.begin(),w.end(),a.begin(),0.);
}
inline double bp(double x,double y) {
    check(pos(x)&&pos(y),"nonpositive input");
    return 1e4*log(x/y);
}
inline double dev(const V& x) {
    if(x.size()<2)return NA;
    double mean=0,sum=0,n=0;
    for(double v:x){double d=v-mean;mean+=d/++n;sum+=d*(v-mean);}
    return sqrt(max(0.,sum/(n-1)));
}
inline uint64_t seed(const string& code,Clock t) {
    return 20261230ULL+uint64_t(t)*1000003ULL+uint64_t(stoi(code));
}
} // namespace replay
