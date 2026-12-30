#include "matching.hpp"

#include <bit>
#include <iostream>
#include <numeric>
#include <random>
#include <set>

namespace {
using namespace m22;
using std::vector;
using std::string;
Count hall_cases=0,hall_permutations=0,record_cases=0,realizations=0,subset_cases=0,invalid_cases=0;

template<class F> void must_fail(F f){
    try { f(); }
    catch(const std::runtime_error&){++invalid_cases;return;}
    throw std::runtime_error("expected failure");
}
void decimal_cases(){
    require(Ratio("0002.000")==Ratio("2"),"scale");
    require(Ratio("1200e-0003")==Ratio("1.20"),"exponent");
    require(Ratio("1.01e+2")==Ratio("101"),"plus exponent");
    require(Ratio("12.0")/Ratio("0.12")==Ratio("100.0"),"scaled quotient");
    require(Ratio("1e128")*Ratio("1e-128")==Ratio("1"),"range");
    require(Ratio("0.1")/Ratio("0.3")==Ratio("1")/Ratio("3"),"equal repeating ratios");
    require(Ratio("1")<Ratio("1.00000000000000000001"),"sub-double level");
    require(Ratio("0.99999999999999999999")<Ratio("2.00000000000000000002")/Ratio("2"),"sub-double quotient");
    require(Ratio("1")<Ratio("1.000000000000000000000000000000000000000000000000000000000000001"),
            "high precision");
    for(auto s:{""," ","0","-0","-0.1","+1","0.000e1","17x","1 0","1.","0.0.",".1",
                "1.2.3","NaN","-Inf","e1","1e","1e++1","1e+-1","1e-129","1e129"})
        must_fail([&]{(void)Ratio(s);});
    must_fail([]{(void)Ratio(string(65,'9'));});
    must_fail([]{Record bad(Ratio("1"),Ratio("1.0"),Ratio("1.25"),1,Z);});
    must_fail([]{Record bad(Ratio("5"),Ratio("4"),Ratio("5"),0,S0);});
    must_fail([]{Record bad(Ratio("3"),Ratio("4"),Ratio("3"),0,S0);});
    must_fail([]{Record bad(Ratio("3"),Ratio("4"),std::nullopt,1,T);});
    must_fail([]{Record bad(Ratio("5"),Ratio("4"),Ratio("5"),-1,Z);});
    must_fail([]{Record bad(Ratio("3"),Ratio("4"),std::nullopt,-1,8);});
}

// All multisets of at most n prefix/suffix requests of lengths 0..n.
// Unused rows are represented by a neutral entry. Duplicate lengths remain distinct.
void requests(int n,vector<int>& tokens,int first) {
    if(static_cast<int>(tokens.size())<n) {
        for(int j=first;j<=2*(n+1);++j) {
            tokens.push_back(j);requests(n,tokens,j);tokens.pop_back();
        }
        return;
    }
    Requests req(n);
    vector<int> adj(n);
    int count=0;
    for(int i=0;i<n;++i)if(tokens[i]){
        ++count;
        const bool prefix=tokens[i]<=n+1;
        const int length=(tokens[i]-1)%(n+1);
        req.add({prefix,length});
        for(int j=0;j<n;++j) if(prefix?j<length:j>=n-length) adj[i]|=1<<j;
    }
    const auto peak=req.solve();
    vector<int> order(n);
    std::iota(order.begin(),order.end(),0);
    int best=0;
    do{
        int good=0;
        for(int i=0;i<n;++i)good+=(adj[i]>>order[i])&1;
        best=std::max(best,good);
        ++hall_permutations;
    }while(std::next_permutation(order.begin(),order.end()));
    int deficit=0;
    for(int mask=0;mask<(1<<n);++mask) {
        int size=0;
        unsigned used=0;
        for(int i=0;i<n;++i) if((mask>>i&1)&&tokens[i]){
            ++size;used|=adj[i];
        }
        deficit=std::max(deficit,size-std::popcount(used));++subset_cases;
    }
    require(best==count-peak.deficit&&deficit==peak.deficit,"matching or subset counterexample");
    ++hall_cases;
}

void check_records(const vector<const Record*>& rows) {
    const Problem problem(rows);
    vector<const Record*> slots;
    int missing=0;
    for(auto* r:rows) if(r->error())slots.push_back(r);else ++missing;
    vector<int> order(slots.size());
    std::iota(order.begin(),order.end(),0);
    std::array<int,comparisons.size()> hi,lo;
    hi.fill(-1000);lo.fill(1000);
    do{
        for(int labels=0;labels<(1<<missing);++labels){
            std::array<int,comparisons.size()> delta{};
            int j=0,k=0;
            for(auto* r:rows){
                bool wrong;
                if(r->error()){
                    const auto& assigned=*slots[order[j++]]->error();
                    const int cmp=compare(assigned,r->cutoff());
                    wrong=r->plus()?cmp>=0:cmp<=0;
                }else wrong=(labels>>k++)&1;
                if(!wrong) continue;
                for(std::size_t p=0;p<comparisons.size();++p){
                    const auto pair=comparisons[p];
                    const int a=pair.left&&(r->flags()&pair.left)==pair.left;
                    const int b=pair.right&&(r->flags()&pair.right)==pair.right;
                    delta[p]+=a-b;
                }
            }
            for(std::size_t p=0;p<comparisons.size();++p) {
                hi[p]=std::max(hi[p],delta[p]);lo[p]=std::min(lo[p],delta[p]);
            }
            ++realizations;
        }
    }while(std::next_permutation(order.begin(),order.end()));
    for(std::size_t p=0;p<comparisons.size();++p){
        const auto& a=comparisons[p];
        const auto t=problem.solve(a).totals;
        require(t.low()==lo[p]&&t.high()==hi[p],"label or action counterexample");
        const auto r=problem.solve({"reversed",a.right,a.left}).totals;
        require(t.low()==-r.high()&&t.high()==-r.low(),"swap");
    }
    ++record_cases;
}

void multisets(const vector<Record>& alphabet,vector<const Record*>& rows,std::size_t start){
    check_records(rows);
    if(rows.size()==3)return;
    for(auto i=start;i<alphabet.size();++i){
        rows.push_back(&alphabet[i]);
        multisets(alphabet,rows,i);
        rows.pop_back();
    }
}

void action_cases(){
    vector<Record> a;
    for(int p:{2,4})for(int n=0;n<=5;++n)for(unsigned flags=0;flags<8;++flags){
        std::optional<Ratio> nav;
        if(n)nav.emplace(std::to_string(n));
        a.emplace_back(Ratio(std::to_string(p)),Ratio("3"),nav,n?int(p==2?n<=2:n>=4):-1,flags);
    }
    vector<const Record*> rows;
    multisets(a,rows,0);
    std::mt19937 gen(20261230);
    for(int n=4;n<=8;++n)for(int test=0;test<12;++test){
        rows.clear();
        for(int i=0;i<n;++i)rows.push_back(&a[8+gen()%(a.size()-8)]);
        check_records(rows);
        std::reverse(rows.begin(),rows.end());
        check_records(rows);
    }

    // Equal thresholds, a single wrong slot, disjoint actions. Only -1 and +1 occur.
    const Record l(Ratio("2"),Ratio("1"),Ratio("2"),1,S0);
    const Record r(Ratio("4"),Ratio("2"),Ratio("3"),0,Z);
    const auto d=Problem({&l,&r}).solve(comparisons[0]).totals;
    require(d.low()==-1&&d.high()==1&&d.observed()==1,"gap example");
    // Shared actions cancel, but the unused slot remains available.
    const Record both(Ratio("2"),Ratio("1"),Ratio("2"),1,S0|Z);
    const Record neither(Ratio("4"),Ratio("2"),Ratio("3"),0,0);
    Problem common({&both,&neither});
    const auto c=common.solve(comparisons[0]).totals;
    const auto self=common.solve(comparisons[3]).totals;
    require(c.low()==0&&c.high()==0&&self.low()==0&&self.high()==1,"shared label failure");
    Problem ties(vector<const Record*>(5000,&both));
    require(ties.duplicates==4999&&ties.equal_edges==25000000&&ties.actual_ties==5000&&
            ties.solve(comparisons[3]).totals.low()==5000,"tie multiplicity");
}
} // namespace

int main()try{
    decimal_cases();
    vector<int> tokens;
    for(int i=0;i<=6;++i)requests(i,tokens,0);
    action_cases();
    std::cout<<"request_multisets="<<hall_cases<<" permutations="<<hall_permutations
             <<" subsets="<<subset_cases<<" record_groups="<<record_cases
             <<" label_permutations="<<realizations<<" invalid="<<invalid_cases<<'\n';
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
