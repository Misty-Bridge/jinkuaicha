#pragma once
#include "forest.hpp"
#include <charconv>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <string_view>
namespace rf21::io {
namespace fs=std::filesystem;
using Str=std::string_view;
using Clock=std::int64_t;
using namespace std::chrono;
constexpr Str original=
    "code,board,date,release,version,base_date,base_known,lag,anchor,reason,cls,lo,hi,ilo,ihi,"
    "disperse,placebo,plo,phi,bootstrap,vol,rcond,q_n,q_last_visible,q_first,q_last,q,qh,mae,log_low,"
    "log_high,r_n,median,plus,minus,r,net,net_give,hull_lo,hull_hi,stable,single,equal,ewls,lasso,ridge,shrink";
constexpr Str projection="date,code,reason,q,qh,mae,log_low,log_high,q_n,lag,cls,anchor,plus,minus";
inline void require(bool ok,Str why) { if(!ok) throw std::invalid_argument(std::string(why)); }
template<class T> T num(Str s) {
    T x{};
    auto [end,ec]=std::from_chars(s.data(),s.data()+s.size(),x);
    require(!s.empty() && ec==std::errc{} && end==s.data()+s.size(),"invalid scalar");
    return x;
}
inline auto civil(int d) {
    year_month_day y{year(d/10000),month(d/100%100),day(d%100)};
    require(d>=10000101 && d<=99991231 && y.ok(),"calendar");
    return sys_days(y);
}
inline int dayno(sys_days t) {
    year_month_day y(t);
    return int(y.year())*10000+unsigned(y.month())*100+unsigned(y.day());
}
inline int asdate(Str s) {
    int d;
    if(s.size()==10 && s[4]=='-' && s[7]=='-')
        d=num<int>(s.substr(0,4))*10000+num<int>(s.substr(5,2))*100+num<int>(s.substr(8,2));
    else { require(s.size()==8,"date format"); d=num<int>(s); }
    (void)civil(d);
    return d;
}
inline int code(Str s) {
    require(s.size()==6 && s.find_first_not_of("0123456789")==Str::npos,"fund code");
    return num<int>(s);
}
inline std::ofstream output(const fs::path& p) {
    require(!fs::exists(p),"refuse to replace an existing file");
    std::ofstream out(p);
    out.exceptions(std::ios::failbit|std::ios::badbit);
    out<<std::setprecision(17);
    return out;
}
struct Csv {
    std::ifstream in;
    std::string row;
    std::array<Str,80> v{};
    int n{},cols{};
    bool full{};
    bool read() {
        if (!std::getline(in,row)) {require(in.eof()&&!in.bad(),"input read");return false;}
        if(!row.empty() && row.back()=='\r') row.pop_back();
        require(!row.empty() && row.size()<16384 && row.find('"')==std::string::npos,"not a simple CSV");
        n=0;
        std::size_t start=0;
        while(true) {
            auto next=row.find(',',start);
            require(n<int(v.size()),"large CSV");
            v[n++]=Str(row).substr(start,next-start);
            if(next==Str::npos) break;
            start=next+1;
        }
        require(!cols || n==cols,"unbalanced record");
        return true;
    }
    Csv(const fs::path& p, Str schema={}, bool reduced=false):in(p) {
        require(in.good() && read(),"empty or missing input");
        full=row==original;
        require(schema.empty()?(full || (reduced && row==projection)):row==schema,"unexpected schema");
        cols=n;
    }
    int date()const { return asdate(v[full?2:0]); }
    Str id()const { (void)code(v[full?0:1]); return v[full?0:1]; }
    Str reason()const { return v[full?9:2]; }
    Fields fields()const {
        auto f=[&](int a,int b) {return num<double>(v[full?a:b]);};
        return Fields{f(26,3),f(27,4),f(28,5),f(29,6),f(30,7),num<int>(v[full?22:8]),
                      num<int>(v[full?7:9]),f(10,10),f(8,11),f(33,12),f(34,13)};
    }
};
} // namespace rf21::io
