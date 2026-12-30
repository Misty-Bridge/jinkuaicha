// RF21 historical cohort. No prices, direction decisions, later reviews or fund
// characteristics are accepted by the feature builder. Individual NAV shocks are
// revealed on T+1 calendar day at 08:00, strictly as a historical scenario.
#include "csv.hpp"
#include <algorithm>
#include <deque>
#include <iostream>
#include <map>
#include <set>
#include <tuple>
using namespace rf21;
using namespace rf21::io;

namespace {
constexpr int first=20210101,last=20231231;
constexpr Clock cutoff=20240101180000;
Clock stamp(int d,int t=150500) {return Clock(d)*1000000+t;}
Clock unlock(int d) {return stamp(dayno(civil(d)+days(1)),80000);}
double bps(double a,double b) {return 1e4*std::log(a/b);}
bool positive(double x) {return x>0 && std::isfinite(x);}
struct Label {double nav; bool event;};
struct Pair {Clock decision,visible; double error,carry;};
struct Fund {
    std::map<int,Label> tape;
    std::deque<Pair> history;
    int last_date=0;
    Clock week=0;
    std::string version;
    int n=0,fit=0;
    void pair(Pair q) {
        require(history.empty() || history.back().visible<q.visible,"repeated reveal");
        history.push_back(q);
        if(history.size()>126) history.pop_front();
    }
};
struct Record {
    int date,code;
    Clock visible;
    Fields f;
    double realized,error;
    Vector x;
    Tails y;
};
struct Audit {
    std::map<std::string,Clock> counts;
    std::map<std::string,double> delta;
    std::map<int,int> days;
    void check(std::string key,double a,double b) {
        if(std::isnan(a) && std::isnan(b)) return;
        require(std::isfinite(a) && std::isfinite(b),key+" domain");
        delta[key]=std::max(delta[key],std::abs(a-b));
        // Independent log/nearest-rank recomputation is a diagnostic. Never
        // replace a frozen score by an audited value, even if within roundoff.
        require(std::abs(a-b)<=1.e-8+1.e-13*std::abs(b),key+" precision");
    }
    void high(std::string key,Clock n) {counts[key]=std::max(counts[key],n);}
};
void verify_history(const Csv& src,Clock now,const Fields& f,const Fund& fund,Audit& a) {
    auto& h=fund.history;
    int n=int(h.size());
    require(n==f.q_n,"history count");
    require(num<Clock>(src.v[23])==(n?h.back().visible:0) &&
            num<Clock>(src.v[24])==(n?h.front().decision:0) &&
            num<Clock>(src.v[25])==(n?h.back().decision:0),"unmatched history endpoint");
    if(n) require(h.back().decision<now && h.back().visible<=now,"unrevealed pair");
    if(n<60) {
        require(std::isnan(f.q)&&std::isnan(f.qh)&&std::isnan(f.mae)&&
                std::isnan(f.log_low)&&std::isnan(f.log_high),"incomplete warmup");
        return;
    }
    std::array<double,126> e{},abs{},carry{};
    int j=0;
    long double total=0;
    for(auto &pair:h) {
        e[j]=pair.error;
        abs[j]=std::abs(pair.error);
        carry[j]=std::abs(pair.carry);
        total+=abs[j++];
    }
    std::sort(e.begin(),e.begin()+n);
    std::sort(abs.begin(),abs.begin()+n);
    std::sort(carry.begin(),carry.begin()+n);
    auto rank=[&](int percent) {return (percent*n+99)/100-1;};
    a.check("q", f.q,abs[rank(90)]);
    a.check("qh",f.qh,carry[rank(90)]);
    a.check("mae",f.mae,double(total/n));
    double original=0;
    for(int i=0;i<n;++i) original+=std::abs(e[i])/n;
    a.check("mae_ordered",f.mae,original);
    a.check("log_low",f.log_low,e[rank(5)]);
    a.check("log_high",f.log_high,e[rank(95)]);
    ++a.counts["calibrations_checked"];
}
void build(const fs::path& root,const fs::path& to) {
    Audit a;
    std::map<int,Fund> funds;
    std::map<int,int> grid;
    Csv cal(root/"lock02/evidence/calendar.csv","idx,date");
    while(cal.read()) {
        const int idx=num<int>(cal.v[0]),d=asdate(cal.v[1]);
        require(idx==int(grid.size()) && (grid.empty()||d>grid.rbegin()->first),"calendar order");
        grid[d]=idx;
    }
    Csv nav(root/"lock02/training/nav.csv","code,date,nav,return_pct,event");
    while(nav.read()) {
        const int c=code(nav.v[0]),d=asdate(nav.v[1]);
        if(d>last) continue;
        const Label y{num<double>(nav.v[2]),nav.v[4]!="none"};
        require(!nav.v[4].empty() && positive(y.nav),"invalid NAV");
        require(funds[c].tape.emplace(d,y).second,"duplicate NAV");
        ++a.counts["labels_seen"];
        if(y.event)++a.counts["historical_events"];
    }
    auto screened=output(to/"cohort.csv");
    screened<<"date,code,version,release,base,base_known,q_n,last_visible,source,eligibility,label_status,used\n";
    std::vector<Record> accepted;
    std::set<int> roster;
    for(int part=0;part<12;++part) {
        Csv in(root/"price8"/("part-"+std::to_string(part))/"estimates.csv");
        while(in.read()) {
            const auto id=in.id();
            const auto c=code(id);
            const int d=in.date();
            require(d<=last,"unexpected post-training forecast");
            const bool eval=d>=first;
            auto& f=funds[c];
            require(d>f.last_date && grid.contains(d),"order");
            f.last_date=d;
            roster.insert(c);
            ++a.counts[eval?"cohort":"warmup"];
            if(eval) {++a.days[d]; ++f.n;}
            auto now=stamp(d),release=num<Clock>(in.v[3]),known=num<Clock>(in.v[6]);
            int base=num<int>(in.v[5]);
            auto date=civil(d);
            require(release==stamp(dayno(date-days(weekday(date).c_encoding())),180000) &&
                    release<now && known<=now && base<d,"clock mismatch");
            if(f.week!=release){f.week=release;f.version=in.v[4];}
            require(f.version==in.v[4],"weekly revision");
            const Fields raw=in.fields();
            auto p=f.tape.lower_bound(d);
            if(p==f.tape.begin()) {
                require(!base && !known && !positive(raw.anchor),"unexpected base");
            } else {
                --p;
                const auto& [prev,item]=*p;
                require(known==unlock(prev) && raw.anchor==item.nav,"last known NAV");
                if(!grid.contains(prev)) {
                    require(!base && !raw.lag && !positive(raw.cls),"unexpected off-grid carry");
                    if(eval) ++a.counts["off_grid"];
                } else require(prev==base && raw.lag==grid.at(d)-grid.at(prev),"lag mismatch");
            }
            verify_history(in,now,raw,f,a);
            const bool valid=in.reason()=="ok";
            require(valid==positive(raw.cls),"estimator status mismatch");
            if(valid) {
                require(positive(raw.anchor) && base && known>0 && raw.lag>=1 && raw.lag<=5 &&
                        f.version.size()==64 && f.version.find_first_not_of("0123456789abcdef")==std::string::npos,
                        "valid estimator identity");
                const double lo=num<double>(in.v[11]),hi=num<double>(in.v[12]);
                require(positive(lo)&&lo<=raw.cls&&raw.cls<=hi&&positive(hi),"outer bounds");
                a.check("plus",raw.plus,bps(hi,raw.cls));
                a.check("minus",raw.minus,bps(raw.cls,lo));
                auto width=[](long double a,long double b) {return double(10000.L*std::log1p((a-b)/b));};
                a.check("plus_log1p",raw.plus,width(hi,raw.cls));
                a.check("minus_log1p",raw.minus,width(raw.cls,lo));
            }
            Vector x{};
            std::string status="ok";
            if(!valid) status="source_invalid";
            else if(raw.q_n<60) status="history_short";
            else {
                try {x=features(raw);}
                catch(const std::invalid_argument&) {status="feature_invalid";}
            }
            // Only after the feature audit. Same-share status is determined from
            // the original NAV event column over (base_date, decision_date].
            const auto label=f.tape.find(d);
            auto visible=unlock(d);
            std::string outcome="ok";
            if(label==f.tape.end()) outcome="no_NAV";
            else if(visible>=cutoff) outcome="not_revealed";
            else if(!valid) outcome="no_forecast";
            else {
                for(auto it=f.tape.upper_bound(base);it!=f.tape.end() && it->first<=d;++it)
                    if(it->second.event) {outcome="unit_event";break;}
            }
            bool use=status=="ok" && outcome=="ok";
            if(eval) {
                ++a.counts["original_"+std::string(in.reason())];
                ++a.counts["screen_"+(status=="ok"?outcome:status)];
                ++a.counts["outcome_"+outcome];
                screened<<d<<','<<id<<','<<f.version<<','<<release<<','<<base<<','<<known<<','<<raw.q_n<<','
                        <<in.v[23]<<','<<in.reason()<<','<<status<<','<<outcome<<','<<use<<'\n';
            }
            if(outcome=="ok") {
                const double realized=label->second.nav;
                const double error=bps(realized,raw.cls);
                require(std::isfinite(error) && now<visible && visible<cutoff,"label clock");
                if(eval&&use) {
                    accepted.push_back({d,c,visible,raw,realized,error,x,targets(error,raw.q)});
                    ++f.fit;
                    a.high("max_label_time",visible);
                    a.high("max_history_time",num<Clock>(in.v[23]));
                    a.high("max_decision",now);
                    a.high("max_base_time",known);
                    if(raw.q<1) ++a.counts["unit_floor"];
                    if(error==0) ++a.counts["target_parity"];
                }
                // The next decision is on a subsequent calendar date at 15:05.
                // verify_history checks that this T+1 release has then unlocked.
                f.pair({now,visible,error,bps(raw.anchor,realized)});
            }
        }
    }
    require(roster.size()==200 && funds.size()==200,"incomplete original roster");
    for(const auto& [date,index]:grid) if(date>=first && date<=last) {
        (void)index;
        require(a.days.at(date)==200,"cohort denominator");
    }
    auto byfund=output(to/"funds.csv");
    byfund<<"code,total,fit\n";
    for(auto& [c,f]:funds) {
        require(f.n==int(a.days.size()),"incomplete fund");
        byfund<<std::setfill('0')<<std::setw(6)<<c<<','<<f.n<<','<<f.fit<<'\n';
        if(f.fit) ++a.counts["funds_fitted"];
    }
    std::sort(accepted.begin(),accepted.end(),[](const auto& i,const auto& j) {
        return std::tie(i.date,i.code)<std::tie(j.date,j.code);
    });
    auto dst=output(to/"train.csv");
    dst<<"date,code,visible,q,qh,mae,log_low,log_high,q_n,lag,cls,anchor,plus,minus,realized,error";
    for(int i=0;i<13;++i) dst<<",x"<<i;
    for(int i=0;i<36;++i) dst<<",y"<<i;
    dst<<'\n';
    for(const auto& r:accepted) {
        const auto& f=r.f;
        dst<<r.date<<','<<std::setw(6)<<std::setfill('0')<<r.code<<','<<r.visible<<','<<f.q<<','<<f.qh<<','
           <<f.mae<<','<<f.log_low<<','<<f.log_high<<','<<f.q_n<<','<<f.lag<<','<<f.cls<<','<<f.anchor<<','
           <<f.plus<<','<<f.minus<<','<<r.realized<<','<<r.error;
        for(float v:r.x) dst<<','<<v;
        for(double v:r.y) dst<<','<<int(v);
        dst<<'\n';
    }
    dst.close();screened.close();byfund.close();
    a.counts["days"]=a.days.size();
    a.counts["eligible"]=accepted.size();
    a.counts["funds"]=roster.size();
    auto info=output(to/"audit.csv");
    info<<"key,value\n";
    for(auto& [key,value]:a.counts) info<<key<<','<<value<<'\n';
    for(auto& [key,value]:a.delta) info<<"max_abs_diff_"<<key<<','<<value<<'\n';
    info.close();
    std::cout<<"PASS full="<<a.counts["cohort"]<<" accepted="<<accepted.size()<<" funds="<<roster.size()<<'\n';
}
} // namespace
int main(int argc,char** argv) try {
    require(argc==3,"rf21_prepare OLD_ROOT NEW_FOLDER");
    require(fs::create_directory(argv[2]),"refuse existing directory");
    build(argv[1],argv[2]);
} catch(const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
