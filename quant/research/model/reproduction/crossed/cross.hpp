#pragma once
#include "nav_policy/stats.hpp"

namespace crossed {
using navtrial::check;
using navtrial::missing;
using navtrial::valid;
using navtrial::I;
using navtrial::Reader;
using navtrial::V;
using navtrial::ratio;
using navtrial::output;
using navtrial::Blocks;
namespace fs = std::filesystem;

struct Chosen {
    int n{},k{};
    bool match{}, w0{}, w1{}, alternate{};
};
struct Record {
    int date{},code{},board{},local{};
    std::string status, quote;
    bool eligible{}, paired{}, original{};
    int s0{},s1{};
    double q0=missing, q1=missing, z0=missing,z1=missing,z0_alt=missing;
    int n{},seq{},base{};
    std::string version;
    std::array<Chosen,2> chosen{};
    std::string state;
    int y=9;
    bool common() const { return eligible && paired && s0 && s1; }
};
using Sample = std::vector<Record*>;
using Board = std::pair<int,int>;
inline void choose(Sample group,int scope) {
    Sample pool;
    for (auto x : group) if (x->common()) pool.push_back(x);
    const int n=int(pool.size());
    const bool usable=n>=5;
    const int k=usable ? int(std::count_if(pool.begin(),pool.end(),[](auto x){return x->z1>2;})) : 0;
    for (auto x : group) {
        auto& z=x->chosen.at(scope);
        z.n=n; z.k=k;
        z.match=usable && x->common();
        z.w1=z.match && x->z1>2;
    }
    if (!k) return;
    auto order=[&](double Record::*value, bool Chosen::*selected) {
        std::sort(pool.begin(),pool.end(),[&](auto a, auto b) {
            return std::pair{-(a->*value),a->code} < std::pair{-(b->*value),b->code};
        });
        for (int j=0;j<k;++j) pool[j]->chosen.at(scope).*selected=true;
    };
    order(&Record::z0,&Chosen::w0);
    order(&Record::z0_alt,&Chosen::alternate);
}
constexpr auto header="date,code,board,local,status,quote,eligible,paired,original,s0,s1,q0,q1,z0,z1,z0_alt,n,seq,base,version,"
                      "b_n,b_k,b_match,b_w0,b_w1,b_alt,c_n,c_k,c_match,c_w0,c_w1,c_alt";
inline void emit(std::ostream& t, const Record& x) {
    t << x.date << ',' << std::setfill('0') << std::setw(6) << x.code << ',' << x.board << ',' << x.local
      << ',' << x.status << ',' << x.quote << ',' << x.eligible << ',' << x.paired << ',' << x.original
      << ',' << x.s0 << ',' << x.s1 << ',' << x.q0 << ',' << x.q1 << ',' << x.z0 << ',' << x.z1
      << ',' << x.z0_alt << ',' << x.n << ',' << x.seq << ',' << x.base << ',' << x.version;
    for (const auto& z : x.chosen)
        t << ',' << z.n << ',' << z.k << ',' << z.match << ',' << z.w0 << ',' << z.w1 << ',' << z.alternate;
    t << '\n';
}
inline Record parse(Reader& src) {
    Record x;
    auto i=[&]() { return src.num(); };
    auto v=[&]() { return src.num<double>(); };
    x.date=i(); x.code=i(); x.board=i(); x.local=i(); x.status=src.token(); x.quote=src.token();
    x.eligible=i(); x.paired=i(); x.original=i(); x.s0=i(); x.s1=i();
    x.q0=v(); x.q1=v(); x.z0=v(); x.z1=v(); x.z0_alt=v(); x.n=i(); x.seq=i(); x.base=i(); x.version=src.token();
    for (auto& z : x.chosen) {
        z.n=i(); z.k=i(); z.match=i(); z.w0=i(); z.w1=i(); z.alternate=i();
    }
    return x;
}
inline constexpr std::array names{"C00","C10","C01","C11","U","V","D","estimate_at_0","select_at_1",
                                   "select_at_0","estimate_at_1"};
template<class T> using Vector=std::array<T,names.size()>;
template<class T> inline Vector<T> contrast(T a,T b,T c,T d) {
    return {a,b,c,d,(b-a+d-c)/2,(c-a+d-b)/2,d-a,b-a,d-b,c-a,d-c};
}
// Numerators are twice the number correct. In particular U and V are
// exact half counts. Missing y is a single variable shared by all cells.
inline Vector<I> contribution(int s0,int s1,int w0,int w1,int y) {
    check(std::abs(s0)==1 && std::abs(s1)==1 && std::abs(y)<=1 &&
          (w0==0 || w0==1) && (w1==0 || w1==1),"invalid comparison");
    const I c0=2*(s0==y), c1=2*(s1==y);
    auto a=contrast<I>(c0*w0,c1*w0,c0*w1,c1*w1);
    check(a[4]+a[5]==a[6] && a[7]+a[8]==a[6] && a[9]+a[10]==a[6],"identity");
    return a;
}
struct Grid {
    I quota{},anchor{},both{},unknown{},unknown0{},unknown1{},flip{},flip_both{},flip0{},flip1{},switches{};
    I ties0{},ties1{},changed_by_reciprocal{};
    Vector<I> known{},lower{},upper{};
    void add(int s0,int s1,const Chosen& w,int y) {
        if (!w.match) return;
        quota+=w.w1; anchor+=w.w0;
        both+=w.w0 && w.w1;
        flip+=s0!=s1;
        flip_both+=w.w0 && w.w1 && s0!=s1;
        flip0+=w.w0 && s0!=s1;
        flip1+=w.w1 && s0!=s1;
        switches+=!w.w0 && w.w1;
        changed_by_reciprocal+=w.w0!=w.alternate;
        if (!w.w0 && !w.w1) return;
        if (y!=9) {
            auto a=contribution(s0,s1,w.w0,w.w1,y);
            for (std::size_t j=0;j<names.size();++j) {
                known[j]+=a[j]; lower[j]+=a[j]; upper[j]+=a[j];
            }
            ties0+=w.w0 && y==0; ties1+=w.w1 && y==0;
            return;
        }
        ++unknown;
        unknown0+=w.w0;
        unknown1+=w.w1;
        const auto p=contribution(s0,s1,w.w0,w.w1,1);
        const auto m=contribution(s0,s1,w.w0,w.w1,-1);
        const auto z=contribution(s0,s1,w.w0,w.w1,0);
        for (std::size_t j=0;j<names.size();++j) {
            lower[j]+=std::min({p[j],m[j],z[j]});
            upper[j]+=std::max({p[j],m[j],z[j]});
        }
    }
    Vector<double> observed() const {
        check(quota==anchor && quota==both+switches,"quota");
        const I n0=quota-unknown0, n1=quota-unknown1;
        if (!n0 || !n1) {
            Vector<double> z; z.fill(missing); return z;
        }
        return contrast(50.*known[0]/n0,50.*known[1]/n0,50.*known[2]/n1,50.*known[3]/n1);
    }
};
struct Rate {
    I pool{},n{},unknown{},right{},parity{},premium{},premium_right{},premium_unknown{};
    void add(int pred,bool take,int y) {
        ++pool;
        if (!take) return;
        check(std::abs(pred)==1,"threshold direction");
        ++n; unknown+=y==9; right+=y==pred; parity+=y==0;
        premium+=pred>0;
        premium_right+=pred>0 && pred==y;
        premium_unknown+=pred>0 && y==9;
    }
    void plus(const Rate& r) {
        pool+=r.pool; n+=r.n; unknown+=r.unknown; right+=r.right; parity+=r.parity;
        premium+=r.premium; premium_right+=r.premium_right; premium_unknown+=r.premium_unknown;
    }
    void report(std::ostream& t) const {
        t << ',' << pool << ',' << n << ',' << unknown << ',' << right << ',' << n-unknown-right
          << ',' << parity << ',' << premium << ',' << premium_right << ',' << premium_unknown
          << ',' << ratio(100.*n,pool) << ',' << ratio(100.*right,n-unknown)
          << ',' << ratio(100.*(n-unknown-right),pool) << ',' << ratio(100.*(n-right),pool)
          << ',' << ratio(100.*right,n) << ',' << ratio(100.*(right+unknown),n);
    }
};
} // namespace crossed
