#pragma once

#include "exact.hpp"

#include <limits>
#include <optional>
#include <vector>

namespace m22 {
// A mask with multiple flags denotes their intersection. Mask zero is silence.
inline constexpr unsigned Z = 1, S0 = 2, T = 4;
inline bool answers(unsigned flags, unsigned mask) {
    return mask!=0 && (flags & mask)==mask;
}
struct Pair { const char* name; unsigned left, right; };
inline constexpr std::array<Pair,10> comparisons{{
    {"S0-Z",S0,Z}, {"T-Z",T,Z}, {"S0-T",S0,T},
    {"Z",Z,0}, {"S0",S0,0}, {"T",T,0},
    {"S0_and_Z",S0|Z,0}, {"T_and_Z",T|Z,0}, {"S0_and_T",S0|T,0}, {"all_three",S0|T|Z,0}
}};

class Record {
    Ratio cutoff_;
    std::optional<Ratio> error_;
    bool plus_;
    int loss_;
    unsigned flags_;
public:
    Record(const Ratio& p, const Ratio& v, const std::optional<Ratio>& nav, int loss, unsigned flags)
      : cutoff_(p/v), plus_(v<p), loss_(loss), flags_(flags) {
        require(flags<=7,"unknown action flag");
        require(!(p==v),"zero estimated direction");
        if(nav) {
            error_=*nav/v;
            const bool wrong=plus_ ? !( *nav < p ) : !( p < *nav );
            require(loss==static_cast<int>(wrong),"loss inconsistent at supplied precision");
        } else {
            require(loss==-1,"unverified position needs loss -1");
        }
    }
    const Ratio& cutoff() const {return cutoff_;}
    const auto& error() const {return error_;}
    int loss() const {return loss_;}
    bool plus() const {return plus_;}
    unsigned flags() const {return flags_;}
};

struct Request {bool prefix; int length;};
struct Boundary {
    int less, leq, loss;
    bool plus;
    unsigned flags;
    // Wrong includes equality, correct excludes it, on either side.
    Request wanted(int n,bool wrong) const {
        if (plus) return wrong ? Request{false,n-less} : Request{true,less};
        return wrong ? Request{true,leq} : Request{false,n-leq};
    }
};

struct Peak {int deficit=0,a=0,h=0;};
class Requests {
    std::vector<int> left_,right_;
public:
    explicit Requests(int n):left_(n+1),right_(n+1){}
    void add(Request req) {
        ++(req.prefix ? left_ : right_).at(req.length);
    }
    // Suffix running maximum H, with a witnessing suffix size.
    Peak solve() const {
        const int n=static_cast<int>(left_.size())-1;
        struct Best {int excess=0,h=0;};
        std::vector<Best> best(n+1);
        int count=0;
        for(int h=0;h<=n;++h) {
            count+=right_[h];
            if(h) best[h]=best[h-1];
            if(count-h>best[h].excess) best[h]={count-h,h};
        }
        Peak result;
        count=0;
        for(int a=0;a<=n;++a) {
            count+=left_[a];
            const auto& [right,h]=best[n-a];
            const int excess=count-a+right;
            if(excess>result.deficit) result={excess,a,h};
        }
        return result;
    }
};

using Count=long long;
struct Totals {
    Count admitted=0,verified=0;
    Count a=0,b=0,both=0,known_a_only=0,known_b_only=0;
    Count missing_a_only=0,missing_b_only=0,missing_both=0;
    Count wrong_a=0,wrong_b=0,wrong_both=0;
    Count lower_deficit=0,upper_deficit=0;
    Count observed() const {return wrong_a-wrong_b;}
    Count fixed_low() const {return observed()-missing_b_only;}
    Count fixed_high() const {return observed()+missing_a_only;}
    Count known_low() const {return -known_b_only+lower_deficit;}
    Count known_high() const {return known_a_only-upper_deficit;}
    Count low() const {return known_low()-missing_b_only;}
    Count high() const {return known_high()+missing_a_only;}
    Count common_quota(Pair p) const {
        if(!p.right) return a;
        return a==b ? a : 0;
    }
    void add(const Totals& t) {
        admitted+=t.admitted;verified+=t.verified;
        a+=t.a;b+=t.b;both+=t.both;
        known_a_only+=t.known_a_only;known_b_only+=t.known_b_only;
        missing_a_only+=t.missing_a_only;missing_b_only+=t.missing_b_only;missing_both+=t.missing_both;
        wrong_a+=t.wrong_a;wrong_b+=t.wrong_b;wrong_both+=t.wrong_both;
        lower_deficit+=t.lower_deficit;upper_deficit+=t.upper_deficit;
    }
    void check() const {
        require(0<=verified&&verified<=admitted&&a+b-both<=admitted &&
                a==both+known_a_only+missing_a_only&&b==both+known_b_only+missing_b_only&&
                missing_a_only+missing_b_only+missing_both<=admitted-verified&&
                wrong_both+missing_both<=both&&
                wrong_a>=wrong_both&&wrong_a<=wrong_both+known_a_only&&
                wrong_b>=wrong_both&&wrong_b<=wrong_both+known_b_only&&
                known_low()<=observed()&&observed()<=known_high()&&
                low()<=fixed_low()&&fixed_high()<=high()&&
                low()>=both-b&&high()<=a-both, "inconsistent matching result");
    }
};
struct Solution {Totals totals; Peak lower,upper;};

class Problem {
    std::vector<Boundary> rows_;
    int n_=0;
public:
    Count duplicates=0, equal_edges=0, actual_ties=0, positive=0;
    explicit Problem(const std::vector<const Record*>& records) {
        require(records.size()<static_cast<std::size_t>(std::numeric_limits<int>::max()/2),"group too large");
        std::vector<Ratio> slots;
        slots.reserve(records.size());
        for(auto* r:records) if(r->error()) slots.push_back(*r->error());
        std::sort(slots.begin(),slots.end());
        n_=static_cast<int>(slots.size());
        for(int i=1;i<n_;++i) duplicates+=slots[i]==slots[i-1];
        rows_.reserve(records.size());
        for(auto* r:records) {
            int lt=-1,le=-1;
            positive+=r->plus();
            if(r->error()){
                auto [lo,hi]=std::equal_range(slots.begin(),slots.end(),r->cutoff());
                lt=static_cast<int>(lo-slots.begin());
                le=static_cast<int>(hi-slots.begin());
                equal_edges+=le-lt;
                actual_ties+=*r->error()==r->cutoff();
            }
            rows_.push_back({lt,le,r->loss(),r->plus(),r->flags()});
        }
    }
    int slots()const {return n_;}
    const auto& rows()const {return rows_;}
    Solution solve(Pair p) const {
        Solution s;
        auto& t=s.totals;
        t.admitted=static_cast<Count>(rows_.size());t.verified=n_;
        Requests lower(n_),upper(n_);
        for(const auto& r:rows_) {
            const bool a=answers(r.flags,p.left), b=answers(r.flags,p.right);
            t.a+=a;t.b+=b;t.both+=a&&b;
            if(r.loss<0) {
                t.missing_a_only+=a&&!b;t.missing_b_only+=b&&!a;t.missing_both+=a&&b;
                continue; // Unverified outcomes remain in place and never supply a slot.
            }
            t.wrong_a+=a&&r.loss;t.wrong_b+=b&&r.loss;t.wrong_both+=a&&b&&r.loss;
            if(a==b) continue; // The original error is still in the sorted slot vector.
            t.known_a_only+=a;t.known_b_only+=b;
            upper.add(r.wanted(n_,a));
            lower.add(r.wanted(n_,b));
        }
        s.lower=lower.solve();s.upper=upper.solve();
        t.lower_deficit=s.lower.deficit;t.upper_deficit=s.upper.deficit;
        t.check();
        return s;
    }
};
} // namespace m22
