#include "scores.hpp"

namespace ext {
namespace {
struct Target{string reason,nav;};
struct Truth {
    map<Key,Target> labels;
    map<string,set<int>> checks;
    int cutoff;
    explicit Truth(const fs::path& dir,int asof):cutoff(asof) {
        File values(dir/"targets.csv",nav_target),events(dir/"events.csv",nav_checks);
        (void)to_day(asof);
        set<string> names;
        while(values.next()){
            auto key=values.key();
            need(label(values["status"])&&key.first<=asof,"bad label");
            if(values["status"]=="ok"){
                need(positive(values.value("nav"))&&visible(key.first)<=at(cutoff,235959),"future or invalid label");
                (void)original::detail::normalized(values["nav"]);
            }else need(values["nav"].empty(),"unverified target has value");
            names.insert(key.second);
            need(labels.emplace(key,Target{values["status"],values["nav"]}).second,"duplicate label");
        }
        while(events.next()){
            auto [d,c]=events.key();
            need(names.contains(c)&&d<=cutoff&&checks[c].insert(d).second,"duplicate or alien event");
        }
    }
    Target retrieve(const Key& key,int anchor){
        auto [d,c]=key;
        auto target=labels.at(key);
        need(anchor==0||(anchor>0&&anchor<d),"anchor interval");
        if(target.reason=="ok"){
            auto& e=checks[c];
            auto event=e.upper_bound(anchor?anchor:d-1);
            if(event!=e.end()&&*event<=d)return {"unit",""};
            if(!anchor)return {"no_anchor",""};
        }
        return target;
    }
};
inline double brier(const Prob& p,double y,array<long double,36>& total){
    double value=0;
    for(size_t j=0;j<p.size();++j){
        double error=p[j]-double((j<18?y:-y)>=grid[j%18]);
        double sq=error*error;
        total[j]+=sq;value+=sq;
    }
    return value/36.;
}
} // namespace

// This path has no quote or choice inputs. It includes funds with no transactions.
void stage_nav(const fs::path& a,const fs::path& b,const fs::path& labels,const fs::path& out,int asof){
    Truth truth(labels,asof);
    auto ledger=history(a);size_t repaired=0;
    auto prior=read_global(b/"mean.csv",repaired);
    File rows(a/"rows.csv",rows_header),scores(b/"forest.csv",tail_header());
    fresh(out);
    auto costs=output(out/"brier.csv"),targets=output(out/"brier_targets.csv");
    costs<<"date,code,board,status,label,observed,forest,global,empirical\n";
    targets<<"side,threshold,n,forest,global,empirical\n";
    array<array<long double,36>,3> totals{};
    Key last{};size_t count=0,n=0;
    while(rows.next()){
        auto key=rows.key();
        need(key>last&&scores.next()&&scores.key()==key,"unaligned blind scores");
        last=key;++count;
        auto v=disclose(ledger,rows,key);
        auto y=truth.retrieve(key,rows.count("base_date"));
        bool good=scores["status"]=="ok"&&y.reason=="ok";
        costs<<key.first<<','<<key.second<<','<<rows["board"]<<','<<scores["status"]<<','<<y.reason<<','<<good;
        if(good){
            double Q=scale(rows.value("q")),z=bp(number(y.nav),rows.value("cls"))/Q;
            const auto p=read_prob(scores.row,3,repaired),own=empirical(v,Q);++n;
            costs<<','<<brier(p,z,totals[0])<<','<<brier(prior,z,totals[1])<<','<<brier(own,z,totals[2])<<'\n';
        }else costs<<",,,\n";
    }
    need(count&&!scores.next()&&truth.labels.size()==count&&!repaired,"unexpected truth or scores");
    for(size_t j=0;j<36;++j){
        targets<<(j<18?1:-1)<<','<<grid[j%18]<<','<<n;
        for(auto& layer:totals){
            targets<<',';
            if(n)targets<<double(layer[j]/n);
        }
        targets<<'\n';
    }
    targets.close();costs.close();
    cout<<"D-nav rows="<<count<<" verified_and_valid="<<n<<'\n';
}

void stage_dir(const fs::path& c,const fs::path& labels,const fs::path& out,int asof){
    Truth truth(labels,asof);
    File choices(c/"choices.csv",chosen_header);
    fresh(out);
    auto answers=output(out/"truth.csv");
    answers<<"date,code,label,verified,true_sign,loss\n";
    size_t count=0,n=0;
    Key last{};
    while(choices.next()){
        auto key=choices.key();
        need(key>last,"duplicate direction row");last=key;++count;
        auto target=truth.retrieve(key,choices.count("base_date"));
        bool complete=target.reason=="ok"&&choices["eligibility"]=="eligible";
        answers<<key.first<<','<<key.second<<','<<target.reason<<','<<complete;
        if(complete){
            ++n;
            int sign=choices.count("sign");
            need(sign==1||sign==-1,"unexpected flat decision");
            int actual=original::sign_decimal(choices["price"],target.nav);
            answers<<','<<actual<<','<<(sign!=actual)<<'\n';
        }else answers<<",,\n";
    }
    need(count==truth.labels.size()&&count,"unexpected target");
    answers.close();
    cout<<"D-dir rows="<<count<<" eligible_and_verified="<<n<<'\n';
}
} // namespace ext
