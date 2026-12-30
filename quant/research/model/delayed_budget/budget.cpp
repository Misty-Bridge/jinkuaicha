#include "budget.hpp"
#include <openssl/sha.h>
#include <algorithm>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace delayed {
namespace {
void need(bool ok,const char* why) { if(!ok) throw std::invalid_argument(why); }
bool bounded(Count n) {return n>=0 && n<=max_count;}
void pair_count(Count n,Count c) {need(bounded(n)&&c>=0&&c<=n,"counts");}
bool valid(Outcome a) {return a==Outcome::correct || a==Outcome::wrong || a==Outcome::unknown;}
void normalize(Request& r) {
    need(r.ordinal>=1 && r.ordinal<=max_count && r.date>0,"invalid period");
    need(r.ranked.size()<=1'000'000 && r.receipts.size()<=2'000'000,"batch size");
    std::set<int> codes;
    for(int c:r.ranked) need(c>=0 && c<=999999 && codes.insert(c).second,"duplicate or invalid candidate");
    for(auto& x:r.receipts) need(x.origin>0 && x.origin<r.ordinal && x.code>=0 &&
                                 x.code<=999999 && valid(x.outcome),"invalid receipt");
    auto& labels=r.receipts;
    std::sort(labels.begin(),labels.end(),[](const auto& a,const auto& b) {
        return std::tie(a.origin,a.code,a.outcome)<std::tie(b.origin,b.code,b.outcome);
    });
    labels.erase(std::unique(labels.begin(),labels.end()),labels.end());
    for(std::size_t j=1;j<labels.size();++j) {
        const auto& a=labels[j-1];const auto& b=labels[j];
        need(a.origin!=b.origin || a.code!=b.code,"conflicting duplicate");
    }
}
}
void Rate::validate() const {need(p>0 && q>p && q<=1'000'000,"invalid rational loss");}
Count Rate::credit(Count correct) const {
    validate();need(bounded(correct),"confirmed count");
    return q*correct/(q-p);
}
Count Rate::required(Count n,Count c) const {
    pair_count(n,c);
    return std::max<Count>(0,n-credit(c));
}
Count Rate::slack(Count capacity,Count n,Count c) const {
    validate();pair_count(n,c);need(bounded(capacity),"capacity");
    return (q-p)*(capacity-n)+q*c;
}
Count Rate::excess(Count errors,Count answers) const {
    validate();pair_count(answers,errors);
    return q*errors-p*answers;
}
std::string sha256(std::string_view bytes) {
    unsigned char md[SHA256_DIGEST_LENGTH];
    if(!SHA256(reinterpret_cast<const unsigned char*>(bytes.data()),bytes.size(),md))
        throw std::runtime_error("digest unavailable");
    constexpr char hex[]="0123456789abcdef";
    std::string s(2*SHA256_DIGEST_LENGTH,'0');
    for(std::size_t i=0;i<SHA256_DIGEST_LENGTH;++i) {
        s[i*2]=hex[md[i]>>4];s[i*2+1]=hex[md[i]&15];
    }
    return s;
}
Ledger::Ledger(Parameters p):parameters_(std::move(p)) {
    const auto& x=parameters_;
    x.rate.validate();
    need(x.delay>=0 && x.delay<=max_count,"delay");
    need(bounded(x.capacity)||x.capacity==unlimited,"initial capacity");
    need(!x.scope.empty() && x.scope.size()<=128 &&
         x.scope.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")
            ==std::string::npos,"scope");
}
std::vector<Key> Ledger::due() const {
    const int day=completed()+1-parameters_.delay;
    std::vector<Key> batch;
    if(!parameters_.delay || day<=0) return batch;
    const auto& origin=frames_.at(day-1);
    for(int i=0;i<origin.state.taken;++i) batch.emplace_back(day,origin.request.ranked.at(i));
    return batch;
}
State Ledger::publish(Request r) {
    normalize(r);
    if(completed() && r.ordinal==completed()) {
        need(r==frames_.back().request,"attempt to rewrite closed batch");
        return frames_.back().state;
    }
    need(r.ordinal==completed()+1 && (!completed() || r.date>frames_.back().request.date),
         "nonconsecutive or stale batch");
    auto& par=parameters_;
    std::map<Key,Outcome> releases;
    for(auto& x:r.receipts) {
        const Key key{x.origin,x.code};
        auto a=answers_.find(key);
        need(a!=answers_.end(),"unaccepted decision");
        need(par.delay && Count(x.origin)+par.delay<=r.ordinal,"early or disabled feedback");
        if(a->second!=Outcome::wait) {
            need(x.outcome==a->second,"late revision");
            continue; // repeated finalized feedback adds no credit
        }
        need(Count(x.origin)+par.delay==r.ordinal,"expired outcome");
        releases.emplace(key,x.outcome);
    }
    State step{};
    step.prior=totals_;
    auto batch=due();
    step.due=batch.size();
    for(auto key:batch) {
        need(answers_.at(key)==Outcome::wait,"already closed");
        auto [it,inserted]=releases.try_emplace(key,Outcome::unknown);
        (void)inserted;
        switch(it->second) {
            case Outcome::correct: ++step.released_correct;break;
            case Outcome::wrong:   ++step.released_wrong;break;
            case Outcome::unknown: ++step.closed_unknown;break;
            default: throw std::logic_error("unresolved receipt");
        }
    }
    need(releases.size()==batch.size(),"unmatched release");
    step.prior.c+=step.released_correct;
    step.prior.m+=step.released_wrong;
    need(step.prior.unresolved()>=0,"invalid settled population");
    const Count proposed=static_cast<Count>(r.ranked.size());
    step.slots=par.capacity==unlimited?unlimited:par.capacity+par.rate.credit(step.prior.c)-step.prior.n;
    if(par.capacity!=unlimited) need(step.slots>=0,"previous prefix infeasible");
    step.taken=par.capacity==unlimited?proposed:std::min(proposed,step.slots);
    step.after=step.prior;
    step.after.n+=step.taken;
    need(bounded(step.after.n),"overflow horizon");
    if(par.capacity!=unlimited)
        need(par.rate.slack(par.capacity,step.after.n,step.after.c)>=0,"new prefix infeasible");
    // All semantic checks precede mutation. An allocation failure requires
    // abandoning this instance and replaying a trusted checkpoint.
    for(const auto& [key,value]:releases) answers_.at(key)=value;
    for(Count j=0;j<step.taken;++j) answers_.emplace(Key{r.ordinal,r.ranked[j]},Outcome::wait);
    frames_.push_back({std::move(r),step});
    totals_=step.after;
    return step;
}
std::string Ledger::journal() const {
    std::ostringstream out;
    out<<"DL1 "<<parameters_.scope<<' '<<parameters_.delay<<' '<<parameters_.capacity<<' '
       <<parameters_.rate.p<<' '<<parameters_.rate.q<<' '<<completed()<<'\n';
    for(auto& frame:frames_) {
        const auto& r=frame.request;
        out<<r.ordinal<<' '<<r.date<<' '<<r.ranked.size();
        for(int code:r.ranked) out<<' '<<code;
        out<<' '<<r.receipts.size();
        for(auto& x:r.receipts) out<<' '<<x.origin<<' '<<x.code<<' '<<static_cast<int>(x.outcome);
        out<<'\n';
    }
    if(!out) throw std::runtime_error("journal encoding");
    return out.str();
}
Seal Ledger::seal() const { return {completed(),sha256(journal())}; }
Ledger Ledger::restore(const Parameters& p,std::string_view bytes,const Seal& trusted) {
    need(trusted.days>=0 && trusted.days<=max_count && sha256(bytes)==trusted.digest,"journal identity");
    std::istringstream in{std::string(bytes)};
    std::string magic;
    Parameters read;
    Count n=0;
    need(bool(in>>magic>>read.scope>>read.delay>>read.capacity>>read.rate.p>>read.rate.q>>n) &&
         magic=="DL1" && read==p && n==trusted.days,"different checkpoint");
    Ledger verified(p);
    for(Count j=0;j<n;++j) {
        Request r;
        int k=0;
        need(bool(in>>r.ordinal>>r.date>>k) && r.ordinal==j+1 && k>=0 && k<=1000000,"journal batch");
        for(int i=0;i<k;++i) {int c;need(bool(in>>c),"truncated candidates");r.ranked.push_back(c);}
        need(bool(in>>k)&&k>=0&&k<=2000000,"journal receipts");
        for(int i=0;i<k;++i) {
            Receipt receipt;
            int z=0;
            need(bool(in>>receipt.origin>>receipt.code>>z),"truncated receipt");
            receipt.outcome=static_cast<Outcome>(z);
            r.receipts.push_back(receipt);
        }
        verified.publish(std::move(r));
    }
    need(verified.journal()==bytes,"journal not canonical");
    return verified;
}
} // namespace delayed
