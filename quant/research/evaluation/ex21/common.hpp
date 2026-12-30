#pragma once
// Research replay. All CSVs are fixed-schema ASCII with no quoting or missing keys.
#include "decimal.hpp"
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
#include <limits>
#include <map>
#include <numeric>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace ext {
using namespace std;
using namespace std::chrono;
namespace fs=std::filesystem;
namespace original=exact_decimal;
using Stamp=int64_t;
using Key=pair<int,string>;
using Fields=vector<string>;
using Prob=array<double,36>;
constexpr double absent=numeric_limits<double>::quiet_NaN();
constexpr array<double,18> grid{0,.125,.25,.5,.75,1,1.25,1.5,2,2.5,3,4,6,8,12,16,32,64};
static_assert(numeric_limits<double>::is_iec559 && numeric_limits<double>::digits==53);

inline void need(bool cond,const string& hint) {if(!cond)throw runtime_error(hint);}
inline bool positive(double x){return isfinite(x)&&x>0;}
inline bool same(double a,double b){return a==b||(isnan(a)&&isnan(b));}
inline bool six(string_view s){return s.size()==6&&s.find_first_not_of("0123456789")==s.npos;}
inline bool label(string_view s){
    return !s.empty()&&s.size()<=80&&s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_")==s.npos;
}
inline bool board(string_view s){return s=="ETF"||s=="LOF";}
template<typename T> T parse(const string& s) {
    T v{};
    auto [end,ec]=from_chars(s.data(),s.data()+s.size(),v);
    need(ec==errc{}&&end==s.data()+s.size()&&isfinite(v),"invalid number");
    return v;
}
inline double number(const string& s){return s.empty()||s=="nan"?absent:parse<double>(s);}
inline int integer(const string& s){return parse<int>(s);}
inline sys_days to_day(int d) {
    auto ymd=year{d/10000}/month{unsigned(d/100%100)}/day{unsigned(d%100)};
    need(d>=10000101&&d<=99991231&&ymd.ok(),"calendar day");
    return sys_days(ymd);
}
inline int date(sys_days d) {
    year_month_day y(d);
    return int(y.year())*10000+int(unsigned(y.month()))*100+int(unsigned(y.day()));
}
inline int daynum(string s){
    if(s.size()==10){need(s[4]=='-'&&s[7]=='-',"date separators");s.erase(7,1);s.erase(4,1);}
    need(s.size()==8,"date width");int d=integer(s);(void)to_day(d);return d;
}
inline Stamp at(int d,int hms=150500){return Stamp(d)*1000000+hms;}
inline Stamp visible(int d){return at(date(to_day(d)+days(1)),80000);}
inline Stamp release(int d){
    auto t=to_day(d);
    return at(date(t-days(weekday(t).c_encoding())),180000);
}
inline Fields split(string s,char sep=','){
    if(!s.empty()&&s.back()=='\r')s.pop_back();
    need(s.find_first_of("\"\r\n\t")==string::npos,"invalid delimiter");
    Fields v;
    for(size_t begin=0;;){
        auto end=s.find(sep,begin);
        v.emplace_back(s.substr(begin,end-begin));
        if(end==string::npos)return v;
        begin=end+1;
    }
}
struct File {
    ifstream in;
    Fields names,row;
    map<string,size_t,less<>> idx;
    explicit File(const fs::path& file,const string& header):in(file){
        string line;
        need(bool(getline(in,line)),"missing input");
        names=split(line);need(names==split(header),"column list");
        for(size_t i=0;i<names.size();++i)need(idx.emplace(names[i],i).second,"duplicate column");
    }
    bool next(){
        string line;
        if(!getline(in,line)){need(in.eof()&&!in.bad(),"input failure");return false;}
        row=split(line);
        need(row.size()==names.size(),"column count");
        return true;
    }
    const string& operator[](string_view key)const{
        auto it=idx.find(key);need(it!=idx.end(),"unknown column");
        return row.at(it->second);
    }
    double value(string_view k)const{return number((*this)[k]);}
    int count(string_view k)const{return integer((*this)[k]);}
    Stamp clock(string_view k)const{return parse<Stamp>((*this)[k]);}
    Key key()const{
        need(six((*this)["code"]),"invalid code");
        return {daynum((*this)["date"]),(*this)["code"]};
    }
};
inline ofstream output(const fs::path& path){
    need(!fs::exists(path),"refuse replacement");
    ofstream f;f.exceptions(ios::failbit|ios::badbit);f.open(path);
    f<<setprecision(numeric_limits<double>::max_digits10);
    return f;
}
inline void fresh(const fs::path& dir){need(fs::create_directory(dir),"new stage required");}
inline double bp(double a,double b){need(positive(a)&&positive(b),"log domain");return 10000.*log(a/b);}
inline const string projection="date,code,reason,q,qh,mae,log_low,log_high,q_n,lag,cls,anchor,plus,minus";
inline const string rows_header="date,code,board,base_date,reason,q_n,q,lag,cls,lo,hi,anchor,first,last,visible";
inline const string history_header="code,decision,visible,residual,anchor_error";
inline string tail_header(){
    string s="date,code,status";
    for(int i=0;i<36;++i)s+=",p"+to_string(i);
    return s;
}
struct Err{int day;Stamp unlocked;double e,h;};
struct Window {
    vector<Err> items;
    size_t end=0;
    span<const Err> advance(int d,int n,Stamp first,Stamp last,Stamp known){
        while(end<items.size()&&items[end].unlocked<=at(d))++end;
        auto length=min<size_t>(126,end);
        auto v=span<const Err>(items).subspan(end-length,length);
        need(int(v.size())==n,"residual count");
        if(n)need(at(v.front().day)==first&&at(v.back().day)==last&&v.back().unlocked==known&&known<=at(d),"residual clock");
        else need(!first&&!last&&!known,"empty history clock");
        return v;
    }
};
inline map<string,Window> history(const fs::path& a){
    File f(a/"history.csv",history_header);
    map<string,Window> out;
    while(f.next()){
        auto& v=out[f["code"]].items;
        int d=daynum(f["decision"]);Stamp t=f.clock("visible");
        need(visible(d)==t&&(v.empty()||v.back().day<d),"residual order");
        auto x=f.value("residual"),h=f.value("anchor_error");
        need(isfinite(x)&&isfinite(h)&&h>=0,"residual integrity");
        v.push_back({d,t,x,h});
    }
    return out;
}
inline span<const Err> disclose(map<string,Window>& ledger,const File& rows,const Key& key) {
    return ledger[key.second].advance(key.first,rows.count("q_n"),rows.clock("first"),rows.clock("last"),rows.clock("visible"));
}
void stage_a(const fs::path& train,const fs::path& shards,const fs::path& out,int parts,int first,int begin,int last);
void stage_b(const fs::path& a,const fs::path& scored,const fs::path& mean,const fs::path& out);
void stage_c(const fs::path& a,const fs::path& b,const fs::path& members,const fs::path& quotes,const fs::path& out);
void stage_nav(const fs::path& a,const fs::path& b,const fs::path& labels,const fs::path& out,int asof);
void stage_dir(const fs::path& c,const fs::path& labels,const fs::path& out,int asof);
}
