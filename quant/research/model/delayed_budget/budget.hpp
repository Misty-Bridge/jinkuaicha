#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace delayed {
using Count=std::int64_t;
using Key=std::pair<int,int>; // publication ordinal, six-digit identifier
inline constexpr Count unlimited=-1;
inline constexpr Count max_count=1'000'000'000;
struct Rate {
    Count p=1,q=20;
    void validate() const;
    Count credit(Count correct) const;
    Count required(Count answered,Count correct) const;
    Count slack(Count capacity,Count answered,Count correct) const;
    Count excess(Count errors,Count answers) const; // in 1/q loss units
    bool operator==(const Rate&)const=default;
};
enum class Outcome : int { wait=0,correct=1,wrong=2,unknown=3 };
struct Receipt {
    int origin=0,code=0;
    Outcome outcome=Outcome::unknown;
    bool operator==(const Receipt&)const=default;
};
struct Request {
    int ordinal=0,date=0;
    std::vector<int> ranked;
    std::vector<Receipt> receipts;
    bool operator==(const Request&)const=default;
};
struct Totals {
    Count n=0,c=0,m=0;
    Count unresolved()const {return n-c-m;}
    bool operator==(const Totals&)const=default;
};
struct State {
    Totals prior,after;
    Count due=0,released_correct=0,released_wrong=0,closed_unknown=0;
    Count slots=0,taken=0;
    bool operator==(const State&)const=default;
};
struct Parameters {
    std::string scope; // trusted immutable forecast/policy namespace
    int delay=5; // 0 = no feedback inside this horizon
    Count capacity=20; // -1 = unbounded reference
    Rate rate{};
    bool operator==(const Parameters&)const=default;
};
struct Seal {
    int days;
    std::string digest;
};
std::string sha256(std::string_view bytes);
class Ledger {
    struct Frame {Request request;State state;};
    Parameters parameters_;
    Totals totals_;
    std::vector<Frame> frames_;
    std::map<Key,Outcome> answers_;
public:
    explicit Ledger(Parameters);
    const Totals& totals() const {return totals_;}
    int completed() const {return static_cast<int>(frames_.size());}
    const auto& answers() const {return answers_;}
    // Only accepted keys are due. Caller may consult labels for this list.
    std::vector<Key> due() const;
    // Atomic with respect to malformed requests. Input must be ranked upstream.
    State publish(Request);
    std::string journal() const;
    Seal seal() const;
    static Ledger restore(const Parameters&,std::string_view journal,const Seal& trusted);
};
} // namespace delayed
