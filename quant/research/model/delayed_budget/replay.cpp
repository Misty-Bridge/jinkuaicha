#include "study.hpp"
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>
using namespace delayed;
namespace fs=std::filesystem;
namespace {
using View=std::string_view;
constexpr Rate rate{};
void require(bool b,View why) {if(!b)throw std::invalid_argument(std::string(why));}
template<class T> T scalar(View s) {
    T v{};
    auto [p,e]=std::from_chars(s.data(),s.data()+s.size(),v);
    require(!s.empty() && p==s.data()+s.size() && e==std::errc{},"malformed scalar");
    return v;
}
bool symbol(View s) {return !s.empty() && s.size()<=64 && s.find_first_not_of(
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-")==s.npos;}
int id(View s) {
    require(s.size()==6 && s.find_first_not_of("0123456789")==s.npos,"code");
    return scalar<int>(s);
}
std::string label(int code) {return std::to_string(1000000+code).substr(1);}
int stamp(View s) {
    using namespace std::chrono;
    const int d=scalar<int>(s);
    require(s.size()==8 && d>=10000101 &&
            year_month_day{year(d/10000),month(d/100%100),day(d%100)}.ok(),"calendar key");
    return d;
}
struct Reader {
    std::ifstream f;
    std::string line;
    std::vector<View> v;
    int n=0;
    Reader(const fs::path& path,View header):f(path) {
        require(bool(f)&&next()&&line==header,"missing input or unexpected header");
        n=v.size();
    }
    bool next() {
        if(!std::getline(f,line)){require(f.eof()&&!f.bad(),"read error");return false;}
        if(!line.empty()&&line.back()=='\r') line.pop_back();
        require(!line.empty()&&line.size()<=1024,"blank or too long");
        v.clear();
        std::size_t i=0;
        while(true) {
            auto j=line.find(',',i);
            v.push_back(View(line).substr(i,j-i));
            if(j==line.npos)break;
            i=j+1;
        }
        require(!n || n==int(v.size()),"CSV width");
        return true;
    }
};
std::string bytes(const fs::path& p) {
    std::ifstream f(p,std::ios::binary);
    require(f.good(),"missing source");
    return std::string(std::istreambuf_iterator<char>(f),{});
}
struct Writer {
    std::ofstream f;
    explicit Writer(const fs::path& path,View header):f(path,std::ios::binary) {
        f.exceptions(std::ios::failbit|std::ios::badbit);
        f<<std::setprecision(19)<<header<<'\n';
    }
    template<class T,class... Args> void put(const T& first,const Args&... rest) {
        f<<first;
        ((f<<','<<rest),...);
        f<<'\n';
    }
    void close(){f.close();}
};
void save(const fs::path& path,View data) {
    std::ofstream f(path,std::ios::binary);
    f.exceptions(std::ios::failbit|std::ios::badbit);
    f<<data;
    f.close();
}
std::string number(long double x) {std::ostringstream out;out<<std::setprecision(19)<<x;return out.str();}
std::string ratio(Count n,Count d) {return d?number(static_cast<long double>(n)/d):"NA";}
struct Fund {std::string board;Count eligible{},proposed{};};
struct Panel {
    std::vector<Day> days;
    std::map<int,std::size_t> calendar;
    std::map<int,Fund> roster;
    std::map<std::pair<int,std::string>,Count> reasons;
    std::map<Key,Outcome> final;
    Count slots{},eligible{},positive{},negative{},parity{},proposed{};
    std::string scope;
};
std::string source_token(const fs::path& dir,std::string rule) {
    // This identity is for replay/audit only. Realizations are not a model input.
    std::string s="DL1-"+rule;
    for(auto p:{"calendar.csv","roster.csv","decisions.csv"})s+=sha256(bytes(dir/p));
    return sha256(s);
}
Panel load(const fs::path& dir,std::string rule,Policy policy) {
    Panel p;
    p.scope=source_token(dir,rule);
    Reader cal(dir/"calendar.csv","date");
    while(cal.next()) {
        const int d=stamp(cal.v[0]);
        require(p.days.empty()||d>p.days.back().date,"calendar order");
        p.calendar[d]=p.days.size();
        p.days.push_back({d,0,{}});
    }
    Reader members(dir/"roster.csv","code,board");
    while(members.next()) {
        int code=id(members.v[0]);
        require(symbol(members.v[1]) && p.roster.emplace(code,Fund{std::string(members.v[1])}).second,
                "roster identity");
    }
    require(!p.days.empty() && !p.roster.empty() && p.days.size()<=max_count/p.roster.size(),"scope size");
    const Count total=Count(p.days.size()*p.roster.size());
    std::map<int,std::size_t> position;
    for(auto& [c,x]:p.roster)position.emplace(c,position.size());
    std::vector<bool> seen(total);
    Reader decisions(dir/"decisions.csv","date,code,eligible,sign,score,reason");
    while(decisions.next()) {
        const auto& v=decisions.v;
        int date=stamp(v[0]),code=id(v[1]),eligible=scalar<int>(v[2]),sign=scalar<int>(v[3]);
        std::size_t idx=p.calendar.at(date),key=idx*p.roster.size()+position.at(code);
        require(!seen.at(key) && (eligible==1 || eligible==0) && symbol(v[5]),"eligibility record");
        seen[key]=true;
        ++p.slots;
        ++p.reasons[{eligible,std::string(v[5])}];
        if(!eligible) {require(sign==0 && v[4].empty(),"ineligible forecasts must be blank");continue;}
        auto& day=p.days.at(idx);
        auto& fund=p.roster.at(code);
        ++day.eligible;++fund.eligible;++p.eligible;
        auto score=scalar<double>(v[4]);
        const bool proposal=proposes(policy,sign,score);
        if(sign>0)++p.positive;else if(sign<0)++p.negative;else ++p.parity;
        if(!proposal)continue;
        day.proposals.push_back({code,sign,score});
        ++fund.proposed;++p.proposed;
    }
    require(p.slots==total,"incomplete calendar x roster");
    std::set<Key> required;
    for(std::size_t i=0;i<p.days.size();++i) {
        order(p.days[i],policy);
        for(auto& a:p.days[i].proposals)required.emplace(int(i+1),a.code);
    }
    // Freeze eligibility and rank first. This lazy lookup store is not supplied
    // to the ledger. Only due or post-horizon accepted decisions are looked up.
    Reader results(dir/"labels.csv","date,code,result");
    while(results.next()) {
        auto& v=results.v;
        Key k{int(p.calendar.at(stamp(v[0]))+1),id(v[1])};
        require(required.erase(k)==1 && (v[2]=="U"||v[2]=="C"||v[2]=="M"),"unknown/duplicate label key");
        p.final.emplace(k,v[2]=="U"?Outcome::unknown:v[2]=="C"?Outcome::correct:Outcome::wrong);
    }
    require(required.empty() && source_token(dir,rule)==p.scope,"missing label or changed inputs");
    return p;
}
struct Output {
    fs::path dir;
    Writer daily,summary,profile,demand,selection,funds,pairs,pins;
    explicit Output(const fs::path& d):dir(d),
        daily(d/"daily.csv","delay,r,date,opportunities,eligible,technical,proposed,threshold_abstained,capacity_blocked,answered,due,new_C,new_M,new_U,N_before,C_before,M_before,U_before,capacity_before,N_end,C_end,M_end,U_end,slack_units,worst_excess_units,final_C_day,final_M_day,final_U_day"),
        summary(d/"summary.csv","delay,r,days,funds,opportunities,eligible,eligible_positive,eligible_negative,eligible_parity,technical,proposed,threshold_abstained,blocked,active_abstention,answered,answered_positive,answered_negative,coverage_all,coverage_eligible,answer_fraction_of_proposals,now_C,now_M,now_U,now_not_due,now_due_unknown,post_horizon_released,final_C,final_M,final_U,verified_accuracy,accuracy_low,accuracy_high,error_rate_high,guaranteed_error_cap,loss_low,loss_high,excess_low,excess_high,excess_low_per_opportunity,excess_high_per_opportunity,now_excess_low,now_excess_high,peak_worst_excess,first_peak_date,zero_answer_days,longest_zero_run,days_with_proposals,days_partly_or_fully_blocked,days_blocked_all,never_answered_funds,top10_count,top10_share,remaining_slots"),
        profile(d/"profile.csv","delay,r_star,r_inf,difference,max_lag,first_star_date,N_star,C_before_star,C_final_star,A_star,B_star,first_inf_date,N_inf,C_before_inf,C_final_inf,first_lag_date,N_lag,C_before_lag,C_final_lag"),
        demand(d/"demand.csv","delay,date,N_all,C_before,C_final,A,B,required"),
        selection(d/"selection.csv","delay,r,date,code,rank,sign,score,taken,at_close,post_horizon"),
        funds(d/"funds.csv","delay,r,code,board,opportunities,eligible,proposed,answered,correct,wrong,unknown"),
        pairs(d/"paired.csv","delay_a,r_a,delay_b,r_b,n_a,n_b,both,both_unknown,a_only_unknown,b_only_unknown,known_wrong_delta,excess_delta_low,excess_delta_high,accuracy_delta_low,accuracy_delta_high"),
        pins(d/"checkpoints.csv","delay,r,days,scope,sha256,path") {}
    void close() {daily.close();summary.close();profile.close();demand.close();
        selection.close();funds.close();pairs.close();pins.close();}
};
char mark(Outcome x) {
    return x==Outcome::correct?'C':x==Outcome::wrong?'M':x==Outcome::wait?'P':'U';
}
std::string r_name(Count r) {return r==unlimited?"all":std::to_string(r);}
std::string delay_name(int d) {return d?std::to_string(d):"none";}
std::string loss(Count units) {return ratio(units,rate.q);}
std::string value(const std::optional<long double>& x) {return x?number(*x):"NA";}
void profile(const Panel& p,Output& o,const Trace& full,const Parameters& spec,const Lookup& lookup) {
    auto q=requirement(p.days,full,rate);
    auto tag=delay_name(spec.delay);
    const auto& a=q.rows[q.tight];
    const auto& b=q.rows[q.hindsight];
    const auto& c=q.rows[q.lag];
    o.profile.put(tag,q.initial,q.minimum_post,q.initial-q.minimum_post,q.max_gap,
                  a.date,a.n,a.c_before,a.c_eventual,a.A,a.B,b.date,b.n,b.c_before,b.c_eventual,
                  c.date,c.n,c.c_before,c.c_eventual);
    for(auto& day:q.rows)o.demand.put(tag,day.date,day.n,day.c_before,day.c_eventual,day.A,day.B,day.required);
    auto trial=spec;
    trial.capacity=q.initial;
    require(simulate(p.days,trial,lookup).after_settlement==full.after_settlement,"r_star did not admit all");
    if(q.initial) {
        --trial.capacity;
        require(simulate(p.days,trial,lookup).final.n<full.final.n,"smaller capacity admitted all");
    }
}
void report(const Panel& p,Output& o,const Parameters& spec,const Trace& t) {
    const auto delay=delay_name(spec.delay),r=r_name(spec.capacity);
    const auto& n=t.final;
    const auto end=t.steps.back().after;
    std::string path="journals/d"+delay+"_r"+r+".txt";
    save(o.dir/path,t.journal);
    require(sha256(bytes(o.dir/path))==t.seal.digest,"written journal");
    o.pins.put(delay,r,t.seal.days,spec.scope,t.seal.digest,path);
    Count missing=0,run=0,longest=0,blocked_all=0,blocked=0,proposed_days=0,top=0,zeros=0;
    Count peak=std::numeric_limits<Count>::min(),peak_date=0,positive=0,negative=0,pending=0;
    std::map<int,Totals> by_fund;
    const Count funds=p.roster.size();
    for(std::size_t j=0;j<p.days.size();++j) {
        const auto& d=p.days[j];
        const auto& s=t.steps[j];
        const Count proposals=d.proposals.size();
        if(!s.taken) {++missing;longest=std::max(longest,++run);} else run=0;
        proposed_days+=proposals>0;
        blocked_all+=proposals>0 && !s.taken;
        blocked+=s.taken<proposals;
        Totals current{};
        for(int i=0;i<proposals;++i) {
            const auto& a=d.proposals[i];
            const Key key{int(j+1),a.code};
            const bool accepted=i<s.taken;
            char initial='-',post='-';
            if(accepted) {
                const auto terminal=t.at_close.at(key),result=t.after_settlement.at(key);
                initial=mark(terminal);post=mark(result);
                pending+=terminal==Outcome::wait;
                auto& f=by_fund[a.code];
                ++f.n;++current.n;
                if(result==Outcome::correct){++f.c;++current.c;}
                if(result==Outcome::wrong){++f.m;++current.m;}
                positive+=a.sign>0;negative+=a.sign<0;
            }
            o.selection.put(delay,r,d.date,label(a.code),i+1,a.sign,a.score,int(accepted),initial,post);
        }
        const auto& y=s.after;
        const auto& x=s.prior;
        const Count worst=rate.excess(y.n-y.c,y.n);
        if(worst>peak){peak=worst;peak_date=d.date;}
        auto slack=spec.capacity==unlimited?"NA":std::to_string(rate.slack(spec.capacity,y.n,y.c));
        o.daily.put(delay,r,d.date,funds,d.eligible,funds-d.eligible,proposals,d.eligible-proposals,
            proposals-s.taken,s.taken,s.due,s.released_correct,s.released_wrong,s.closed_unknown,
            x.n,x.c,x.m,x.unresolved(),s.slots==unlimited?"NA":std::to_string(s.slots),
            y.n,y.c,y.m,y.unresolved(),slack,worst,current.c,current.m,current.unresolved());
    }
    std::vector<Count> counts;
    for(auto& [code,description]:p.roster) {
        const auto& z=by_fund[code];
        zeros+=z.n==0;
        counts.push_back(z.n);
        o.funds.put(delay,r,label(code),description.board,p.days.size(),description.eligible,
                    description.proposed,z.n,z.c,z.m,z.unresolved());
    }
    std::sort(counts.begin(),counts.end(),std::greater<Count>());
    for(std::size_t i=0;i<std::min<std::size_t>(10,counts.size());++i) top+=counts[i];
    require(end.n==n.n && n.c>=end.c && n.m>=end.m && pending<=end.unresolved() &&
            n.n==positive+negative && n.n<=p.proposed,"output conservation");
    auto lo=rate.excess(n.m,n.n),hi=rate.excess(n.n-n.c,n.n);
    Count all_abstain=p.slots*rate.p;
    std::string cap="NA",remaining="NA";
    if(spec.capacity!=unlimited) {
        const Count allowance=(rate.q-rate.p)*spec.capacity;
        require(peak<=allowance && hi<=allowance,"prefix bound");
        if(n.n)cap=ratio(std::min(n.n*rate.q,rate.p*n.n+allowance),rate.q*n.n);
        remaining=std::to_string(spec.capacity+rate.credit(end.c)-n.n);
        if(!spec.delay)require(n.n==std::min(p.proposed,spec.capacity),"no feedback limit");
    }
    o.summary.put(delay,r,p.days.size(),funds,p.slots,p.eligible,p.positive,p.negative,p.parity,p.slots-p.eligible,
        p.proposed,p.eligible-p.proposed,p.proposed-n.n,p.eligible-n.n,n.n,positive,negative,
        ratio(n.n,p.slots),ratio(n.n,p.eligible),ratio(n.n,p.proposed),end.c,end.m,end.unresolved(),
        pending,end.unresolved()-pending,end.unresolved()-n.unresolved(),n.c,n.m,n.unresolved(),
        ratio(n.c,n.c+n.m),ratio(n.c,n.n),ratio(n.n-n.m,n.n),ratio(n.n-n.c,n.n),cap,
        loss(all_abstain+lo),loss(all_abstain+hi),loss(lo),loss(hi),ratio(lo,p.slots*rate.q),
        ratio(hi,p.slots*rate.q),loss(rate.excess(end.m,end.n)),loss(rate.excess(end.n-end.c,end.n)),
        loss(peak),peak_date,missing,longest,proposed_days,blocked,blocked_all,zeros,top,ratio(top,n.n),remaining);
}
void execute(const fs::path& source,const fs::path& dest,std::string rule) {
    require(rule=="z"||rule=="tail"||rule=="mix","policy must be z, tail or mix");
    const auto policy=rule=="z"?Policy::z:rule=="tail"?Policy::tail:Policy::mix;
    const auto original_labels=sha256(bytes(source/"labels.csv"));
    const auto p=load(source,rule,policy);
    const Lookup lookup=[&](Key k){return p.final.at(k);};
    require(fs::create_directory(dest),"new destination required");
    require(fs::create_directory(dest/"journals"),"checkpoint folder");
    Output out(dest);
    Writer reasons(dest/"reasons.csv","eligible,reason,count");
    for(auto& [category,n]:p.reasons) reasons.put(category.first,category.second,n);
    reasons.close();
    std::vector<std::pair<Parameters,Trace>> prior;
    for(int delay:{5,1,0}) for(Count r:std::array<Count,6>{20,0,1,5,100,unlimited}) {
        Parameters spec{p.scope,delay,r,rate};
        auto t=simulate(p.days,spec,lookup);
        if(r==unlimited) profile(p,out,t,spec,lookup);
        report(p,out,spec,t);
        for(auto& [alt,b]:prior) {
            auto v=contrast(t,b,rate);
            out.pairs.put(delay_name(delay),r_name(r),delay_name(alt.delay),r_name(alt.capacity),
                t.final.n,b.final.n,v.both,v.unknown_common,v.exclusive_a,v.exclusive_b,
                v.known_error_delta,loss(v.lo_units),loss(v.hi_units),value(v.accuracy_lo),value(v.accuracy_hi));
        }
        // The remaining comparisons require only the final keyed selections.
        Trace compact;
        compact.after_settlement=std::move(t.after_settlement);
        compact.final=t.final;
        prior.emplace_back(spec,std::move(compact));
    }
    out.close();
    require(source_token(source,rule)==p.scope && sha256(bytes(source/"labels.csv"))==original_labels,
            "changed inputs");
    save(dest/"COMPLETE.txt","format=DL1\npolicy="+rule+"\nscope="+p.scope+"\nlabels_sha256="+original_labels+
         "\nrate=1/20\nreplays=18\n");
    std::cout<<"PASS days="<<p.days.size()<<" funds="<<p.roster.size()<<" slots="<<p.slots
             <<" eligible="<<p.eligible<<" proposed="<<p.proposed<<" replays=18\n";
}
}
int main(int argc,char** argv) try {
    require(argc==4,"usage: budget_replay INPUT_DIR NEW_OUTPUT_DIR z|tail|mix");
    execute(argv[1],argv[2],argv[3]);
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
