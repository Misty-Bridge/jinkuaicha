// Independent post-hoc total variation bounds. The input uses integer multiples
// of 1 / denominator, so feasibility and each extremum require no epsilons.
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr unsigned dimensions = 19;
using Int = __int128_t;
using Mask = std::uint32_t;
using Row = std::array<Int, dimensions>;
// Each side's sum of all upper bounds cannot exceed 19 times denominator.
constexpr Int cap = (Int(1) << 121) - 1;

void require(bool ok, const char* reason) {
    if(!ok) throw std::invalid_argument(reason);
}
Int integer(std::istream& in) {
    std::string token;
    require(bool(in >> token) && !token.empty(), "expected unsigned integer");
    Int value = 0;
    for(char c : token) {
        require(c >= '0' && c <= '9', "noninteger quantity");
        const Int digit = c - '0';
        require(value <= (cap - digit) / 10, "denominator or amount too large");
        value = value * 10 + digit;
    }
    return value;
}
std::string digits(Int n) {
    require(n >= 0,"negative result");
    std::string token;
    do {
        token.push_back(char('0' + n % 10));
        n /= 10;
    } while(n);
    std::reverse(token.begin(), token.end());
    return token;
}

struct Block {
    Int mass{}, sum_lo{}, sum_hi{}, chosen_lo{}, chosen_hi{};
    Row lo{},hi{};
};
using Side = std::vector<Block>;
struct Range { Int min{},max{}; };

Side read_side(std::istream& in, unsigned n, unsigned count, Int den) {
    require(count>0 && count<=32, "invalid block count");
    Side out(count);
    Int total = 0;
    for (auto& block : out) {
        block.mass = integer(in);
        require(block.mass <= den - total, "invalid side mass");
        total += block.mass;
        for(unsigned i=0;i<n;++i) {
            block.lo[i] = integer(in);
            block.hi[i] = integer(in);
            require(block.lo[i] <= block.hi[i] && block.hi[i] <= block.mass,
                    "invalid coordinate bounds");
            block.sum_lo += block.lo[i];
            block.sum_hi += block.hi[i];
        }
        require(block.sum_lo <= block.mass && block.mass <= block.sum_hi,
                "infeasible block mass");
    }
    require(total==den,"side mass differs from one");
    return out;
}

// Gray order flips one coordinate each time. Track subset sums for every
// block with O(number of blocks) changes, independent of the dimension.
inline Range update(Side& side, unsigned i, bool add) {
    Range z;
    for(auto& b:side) {
        if(add) {
            b.chosen_lo += b.lo[i];
            b.chosen_hi += b.hi[i];
        } else {
            b.chosen_lo -= b.lo[i];
            b.chosen_hi -= b.hi[i];
        }
        z.min += std::max(b.chosen_lo, b.mass-(b.sum_hi-b.chosen_hi));
        z.max += std::min(b.chosen_hi, b.mass-(b.sum_lo-b.chosen_lo));
    }
    return z;
}

struct Extremum {
    Int value{};
    Mask witness{},ties{1}; // Empty subset contributes a zero difference.
    void visit(Int score, Mask mask) {
        if(score>value) {
            value=score;
            witness=mask;
            ties=1;
        } else if(score==value) {
            ++ties;
            witness=std::min(witness,mask);
        }
    }
};

void run(std::istream& input,std::ostream& out) {
    std::set<std::string> ids;
    out << "key,dimensions,subsets,denominator,minimum,maximum,minimum_mask,maximum_mask,minimum_ties,maximum_ties\n";
    std::string raw;
    while(std::getline(input,raw)) {
        std::istringstream row(raw);
        std::string key,extra;
        require(bool(row>>key) && key.size()<=96 &&
            key.find_first_not_of("0123456789_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos,
            "invalid key");
        require(ids.insert(key).second,"duplicate key");
        Int n0=integer(row),a=integer(row),b=integer(row),den=integer(row);
        require(n0>0 && n0<=dimensions && a<=32 && b<=32 && den>0,"invalid shape");
        unsigned n=unsigned(n0);
        Side p=read_side(row,n,unsigned(a),den), q=read_side(row,n,unsigned(b),den);
        require(!(row>>extra),"unexpected tokens");
        Extremum low,high;
        Mask mask=0,end=Mask(1)<<n;
        for(Mask i=1;i<end;++i) {
            unsigned bit=std::countr_zero(i);
            Mask flag=Mask(1)<<bit;
            mask^=flag;
            bool add=(mask & flag)!=0;
            auto left=update(p,bit,add), right=update(q,bit,add);
            low.visit(left.min-right.max,mask);
            high.visit(left.max-right.min,mask);
        }
        require(low.value<=high.value && high.value<=den,"inconsistent result");
        out<<key<<','<<n<<','<<end<<','<<digits(den)<<','
           <<digits(low.value)<<','<<digits(high.value)<<','
           <<low.witness<<','<<high.witness<<','<<low.ties<<','<<high.ties<<'\n';
    }
    require(!ids.empty() && !input.bad(),"no valid input");
}
}
int main() try {
    // Emit only after all input rows have survived every validation.
    std::ostringstream out;
    run(std::cin,out);
    std::cout<<out.str();
    return std::cout ? 0 : 2;
} catch(const std::exception& e) {
    std::cerr<<"rejected: "<<e.what()<<'\n';
    return 1;
}
