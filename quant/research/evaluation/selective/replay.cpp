// V3, step 1. Inputs contain no quotes, holdings, realised trading filters or fund names.
#include "calibration.hpp"
#include "selective_aux.hpp"
#include <Eigen/Eigenvalues>

namespace replay {
using ml08::Week;
using ml08::Row;
using ml08::Fit;

struct Obs {
    double nav=NA,change=NA;
    string raw;
    bool event=false,adjacent=false;
};
struct Fund {
    string code,board;
    map<Day,Obs> ledger;
};
struct Market {
    Day when;
    V x;
};
struct Input {
    vector<Market> grid;
    vector<Fund> funds;
    vector<size_t> perm;
    string series="V3-0203";
    Input(string key,int shard,int shards) {
        File page(key+".csv"),pool(key+"_pool.csv");
        map<string,vector<size_t>> by;
        series+="|"+key;
        while(pool.next()) {
            auto j=perm.size();
            check(page.cols.at(j+1)==pool["key"],"universe order");
            perm.push_back(j);
            by[pool["group"]].push_back(j);
            series+="|"+pool["key"]+":"+pool["group"];
        }
        check(page.cols.size()==perm.size()+1&&page.cols[0]=="date","pool schema");
        mt19937_64 prng(20261230);
        for(auto& [k,s]:by)
            for(size_t i=s.size();i>1;--i)swap(perm[s[i-1]],perm[s[prng()%i]]);
        while(page.next()) {
            Day day=idx::civil_day(page["date"]);
            check(grid.empty()||grid.back().when<day,"index clock");
            V x;
            for(size_t i=1;i<page.row.size();++i) x.push_back(number(page.row[i]));
            grid.push_back({day,move(x)});
        }
        check(grid.size()>=126,"index history");
        File list("codes.csv"),input("nav.csv");
        map<string,size_t> which;
        set<string> all;
        int pos=0;
        while(list.next()) {
            string c=list["code"],k=list["board"];
            check(code6(c)&&all.insert(c).second&&(k=="LOF"||k=="ETF"),"cohort");
            if(pos++%shards==shard) {
                which[c]=funds.size();
                funds.push_back({c,k,{}});
            }
        }
        check(!funds.empty(),"no assigned funds");
        while(input.next()) {
            string c=input["code"];
            auto i=which.find(c);
            if(i==which.end())continue;
            Obs a{input.value("nav"),input.value("return_pct")/100.,input["nav"],
                  input["event"]!="none"};
            check(posnum(a.nav)&&(!isfinite(a.change)||ret(a.change)),"nav domain");
            auto& ledger=funds.at(i->second).ledger;
            auto d=idx::civil_day(input["date"]);
            check(ledger.emplace(d,move(a)).second,"duplicate fund day");
        }
        for(auto& f:funds) {
            for(size_t j=1;j<grid.size();++j) {
                auto here=f.ledger.find(grid[j].when);
                if(here!=f.ledger.end()&&here!=f.ledger.begin())
                    here->second.adjacent=prev(here)->first==grid[j-1].when;
            }
        }
    }
    static bool posnum(double x){return pos(x);}
};
struct Base {
    size_t offset=0;
    int lag=0;
    Clock visible=0;
    double anchor=NA;
    V a;
    string reason="anchor_missing";
};
Base known_anchor(const Fund& fund,const vector<Market>& grid,size_t t,int delay) {
    Base result;
    auto cur=grid[t].when;
    auto it=fund.ledger.upper_bound(cur-days(delay));
    if(it==fund.ledger.begin())return result;
    --it;
    result.visible=stamp(it->first+days(delay),80000);
    check(result.visible<stamp(cur,150500),"future anchor");
    result.anchor=it->second.nav;
    auto n=lower_bound(grid.begin(),grid.begin()+t,it->first,[](const Market& row,Day d){return row.when<d;});
    if(n==grid.begin()+t||n->when!=it->first) {
        result.reason="anchor_off_grid";return result;
    }
    result.offset=n-grid.begin();result.lag=int(t-result.offset);
    if(result.lag>5){result.reason="anchor_too_old";return result;}
    result.a=grid[t].x;
    if(!good(result.a)){result.reason="index_missing";return result;}
    // Preserve raw one-day returns. Multiplying 1+x then subtracting 1 can change ties.
    if(result.lag>1) {
        V gross(result.a.size(),1.);
        for(size_t j=result.offset+1;j<=t;++j) {
            if(!good(grid[j].x)) {result.reason="index_gap";return result;}
            for(size_t k=0;k<gross.size();++k)gross[k]*=1+grid[j].x[k];
        }
        for(size_t k=0;k<gross.size();++k)result.a[k]=gross[k]-1;
    }
    result.reason=good(result.a)?"ok":"invalid_return";
    return result;
}

string label_status(const Fund& fund,Day base,Day target) {
    if(!fund.ledger.contains(target))return "missing";
    for(auto it=fund.ledger.upper_bound(base);it!=fund.ledger.end()&&it->first<=target;++it)
        if(it->second.event)return "event";
    return "ok";
}
void reveal(Tape& tape,deque<Forecast>& pending,const Input& in,const Fund& fund,Clock now) {
    while(!pending.empty()&&pending.front().visible<=now) {
        auto a=pending.front();pending.pop_front();
        Day target=in.grid[a.location].when;
        if(label_status(fund,in.grid[a.base].when,target)!="ok")continue;
        double nav=fund.ledger.at(target).nav;
        tape.ingest({a.visible,a.decision,bp(nav,a.estimate),abs(bp(a.anchor,nav))});
    }
}
vector<Row> effective(const vector<Row>& full,Clock rel,int window) {
    vector<Row> rows;
    for(size_t i=full.size()-min(full.size(),size_t(window));i<full.size();++i) {
        auto& x=full[i];
        check(x.end<rel && x.visible>x.end,"training clock");
        if(x.visible<=rel && isfinite(x.y)&&good(x.x))rows.push_back(x);
    }
    return rows;
}
struct Diagnostic {
    double volatility=NA,rcond=NA;
    vector<V> boots;
};
Diagnostic diagnostics(const vector<Row>& rows,const Week& week,const string& code,int reps) {
    Diagnostic result;
    if(week.cls.status!="ok")return result;
    V ret20;
    for(size_t i=rows.size()-20;i<rows.size();++i)
        ret20.push_back(1e4*scalar(week.cls.w,rows[i].x));
    result.volatility=dev(ret20);
    int p=int(week.cls.w.size());
    Eigen::MatrixXd x(rows.size(),p);
    for(size_t i=0;i<rows.size();i++)
        x.row(i)=Eigen::Map<const Eigen::VectorXd>(rows[i].x.data(),p);
    Eigen::SelfAdjointEigenSolver<Eigen::MatrixXd> eigen(x.transpose()*x,Eigen::EigenvaluesOnly);
    if(eigen.info()==Eigen::Success) {
        auto& z=eigen.eigenvalues();
        result.rcond=z[p-1]>0?sqrt(max(z[0],0.)/z[p-1]):0;
    }
    if(!reps)return result;
    Matrix copy;V response;
    for(auto& row:rows){copy.push_back(row.x);response.push_back(row.y);}
    result.boots=block_proxy(copy,response,week.cls.w,reps,seed(code,week.release));
    return result;
}
double dispersion(const vector<V>& w,const V& a,double anchor) {
    V values;
    for(auto& b:w)values.push_back(1e4*log1p(scalar(b,a)));
    return pos(anchor)?dev(values):NA;
}
void numbers(ostream& out,const V& v) {
    for(size_t j=0;j<v.size();++j)out<<(j?";":"")<<v[j];
}
} // namespace replay

namespace replay {
struct Runner {
    const Input& in;
    fs::path dir;
    ofstream week,marks,ref;
    int first,last,delay,boots; bool weekly;
    int forecasts=0,versions=0;
    double train_time=0,reduce_time=0,diagnostics_time=0;
    using Time=steady_clock;
    static double elapsed(Time::time_point t) {return duration<double>(Time::now()-t).count();}
    Runner(const Input& in,fs::path dir,int first,int last,int delay,int boots,bool weekly):
        in(in),dir(dir),first(first),last(last),delay(delay),boots(boots),weekly(weekly) {
        check(fs::create_directory(dir),"output directory exists");
        week=output(dir/"weeks.csv");marks=output(dir/"estimates.csv");ref=output(dir/"reference.csv");
        week<<"code,release,until,version,training_n,end_first,end_last,last_available,fit,gap,epsilon,mse,r2,inner,outer,vol,rcond,boots,cls_w,stable_w,groups\n";
        marks<<"code,board,date,release,version,base_date,base_known,lag,anchor,reason,cls,lo,hi,ilo,ihi,disperse,placebo,plo,phi,bootstrap,vol,rcond,q_n,q_last_visible,q_first,q_last,q,qh,mae,log_low,log_high,r_n,median,plus,minus,r,net,net_give,hull_lo,hull_hi,stable,single,equal,ewls,lasso,ridge,shrink\n";
        ref<<"code,date,release,anchor,dividend,split,lo,hi,ilo,ihi,w,a,rows\n";
    }
    void publish(const Fund& fund,const vector<Row>& history,Clock rel,Clock until,
                 Week& w,Diagnostic& diag) {
        ml08::Config config;
        check(config.window==252&&config.pairs==32,"model parameter drift");
        auto allowed=effective(history,rel,config.window);
        auto t=Time::now();
        auto next=train(in.series+"|"+fund.code+"|lag"+to_string(delay),history,rel,until,&w,config);
        train_time+=elapsed(t);
        w=move(next);++versions;
        check(size_t(w.n)==allowed.size(),"training row mismatch");
        if(w.cls.status=="ok") {
            check(w.n>=126&&w.n<=252&&w.version.size()==64,"model version");
            check(w.epsilon==max(1e-8,.05*w.cls.mse),"epsilon");
            check(abs(accumulate(w.cls.w.begin(),w.cls.w.end(),0.)-1)<1e-10,"weight sum");
            check(*min_element(w.cls.w.begin(),w.cls.w.end())>=0,"negative weight");
        }
        t=Time::now();
        diag=diagnostics(allowed,w,fund.code,boots);
        diagnostics_time+=elapsed(t);
        week<<fund.code<<','<<rel<<','<<until<<','<<w.version<<','<<w.n
            <<','<<(allowed.empty()?0:allowed.front().end)<<','<<(allowed.empty()?0:allowed.back().end)
            <<','<<(allowed.empty()?0:allowed.back().visible)<<','<<w.cls.status<<','<<w.cls.gap<<','
            <<w.epsilon<<','<<w.cls.mse<<','<<w.cls.r2<<','<<w.inner.size()<<','<<w.outer.size()
            <<','<<diag.volatility<<','<<diag.rcond<<','<<diag.boots.size()<<',';
        numbers(week,w.cls.w);week<<',';numbers(week,w.stable.w);week<<',';
        for(size_t i=0;i<w.groups.size();++i)week<<(i?";":"")<<w.groups[i];
        week<<'\n';
    }
    void example(const Fund& fund,const vector<Row>& history,const Week& w,
                 const Base& base,Day day,const ml08::Prediction& p) {
        ref<<fund.code<<','<<date(day)<<','<<w.release<<','<<base.anchor<<",0,1,"
           <<p.lo<<','<<p.hi<<','<<p.inner_lo<<','<<p.inner_hi<<',';
        numbers(ref,w.cls.w);ref<<',';numbers(ref,base.a);ref<<',';
        auto rows=effective(history,w.release,252);
        for(size_t i=0;i<rows.size();++i) {
            auto& x=rows[i];
            ref<<(i?"|":"")<<x.end<<';'<<x.visible<<';'<<x.y<<';';numbers(ref,x.x);
        }
        ref<<'\n';
    }
    void run(const Fund& fund) {
        vector<Row> history;
        deque<Forecast> pending;
        Tape tape;
        Week w;
        Diagnostic diag;
        set<int> snapshots;
        size_t first_row=0;
        for(size_t i=0;i<in.grid.size();++i) {
            auto& entry=in.grid[i];
            Day day=entry.when;
            int d=date(day);
            if(d>last)break;
            Clock now=stamp(day,150500), rel=stamp(sunday(day),180000), reveal_at=stamp(day+days(delay),80000);
            if(d>=first) {
                if(rel!=w.release) {
                    if(weekly)reveal(tape,pending,in,fund,rel);
                    if(weekly)tape.update(rel);
                    publish(fund,history,rel,stamp(sunday(day)+days(7),180000),w,diag);
                    first_row=history.size();
                }
                if(!weekly) {reveal(tape,pending,in,fund,now);tape.update(now);}
                ++forecasts;
                check(now>=w.release&&now<w.until,"model expiry");
                Base b=known_anchor(fund,in.grid,i,delay);
                string reason=b.reason;
                double variation=NA,bootstrap=NA;
                ml08::Prediction p,placebo;
                if(reason=="ok" && w.cls.status!="ok") reason="model_"+w.cls.status;
                if(reason=="ok") {
                    auto t=Time::now();
                    p=predict(w,now,b.a,b.anchor);
                    reduce_time+=elapsed(t);
                    if(pos(p.cls)) {
                        pending.push_back({now,reveal_at,p.cls,b.anchor,b.offset,i});
                        if(w.cls.mse>w.lower+w.epsilon||w.inner.empty()||w.cls.gap>w.epsilon||
                           !(pos(p.lo)&&pos(p.hi)&&p.lo<=p.cls&&p.cls<=p.hi)) {
                            reason="bounds";p.lo=p.hi=NA;
                        } else {
                            V q;
                            for(size_t j:in.perm)q.push_back(b.a.at(j));
                            placebo=predict(w,now,q,b.anchor);
                            variation=dispersion(w.inner,b.a,b.anchor);
                            if(boots&&diag.boots.size()==size_t(boots))
                                bootstrap=dispersion(diag.boots,b.a,b.anchor);
                            // One first-available, pre-specified day per fund/year for independent bounds.
                            if(i==first_row&&d>=20210101&&snapshots.insert(d/10000).second)
                                example(fund,history,w,b,day,p);
                        }
                    }else reason="point_invalid";
                }
                auto answer=tape.decide(p.cls,p.lo,p.hi);
                auto& a=tape.weekly;
                marks<<fund.code<<','<<fund.board<<','<<d<<','<<w.release<<','<<w.version<<','
                     <<(b.lag?date(in.grid[b.offset].when):0)<<','<<b.visible<<','<<b.lag<<','<<b.anchor<<','
                     <<reason<<','<<precise(p.cls)<<','<<p.lo<<','<<p.hi<<','<<p.inner_lo<<','<<p.inner_hi<<','
                     <<variation<<','<<placebo.cls<<','<<placebo.lo<<','<<placebo.hi<<','<<bootstrap<<','
                     <<diag.volatility<<','<<diag.rcond<<','<<a.n<<','<<a.last_visible<<','<<a.oldest_decision
                     <<','<<a.last_decision<<','<<a.q<<','<<a.qH<<','<<a.mae<<','<<a.lower<<','<<a.upper
                     <<','<<a.n_R<<','<<a.median_R<<','<<answer.plus<<','<<answer.minus<<','<<answer.R
                     <<','<<answer.status<<','<<answer.answer;
                if(pos(p.cls)) {
                    auto [mn,mx]=minmax_element(b.a.begin(),b.a.end());
                    marks<<','<<b.anchor*(1+(*mn-1e-12))<<','<<b.anchor*(1+(*mx+1e-12));
                } else marks<<",nan,nan";
                for(const Fit* f:{&w.stable,&w.single,&w.equal,&w.ewls,&w.lasso,&w.ridge,&w.shrink}) {
                    double val=b.reason=="ok"&&f->status=="ok"?b.anchor*(1+scalar(f->w,b.a)):NA;
                    marks<<','<<val;
                }
                marks<<'\n';
            }
            // Only after locking today's forecast does its delayed training row enter history.
            auto cur=fund.ledger.find(day);
            double y=cur!=fund.ledger.end()&&cur->second.adjacent?cur->second.change:NA;
            history.push_back({stamp(day,150000),reveal_at,y,entry.x});
        }
    }
    void close() {
        marks.close();week.close();ref.close();
        cout<<"forecasts="<<forecasts<<" versions="<<versions
            <<" train_s="<<train_time<<" predict_s="<<reduce_time
            <<" auxiliary_s="<<diagnostics_time<<'\n';
    }
};
} // namespace replay
int main(int argc,char** argv) try {
    using namespace replay;
    check(argc==10,"forecast09 POOL DEST SHARD COUNT START LAST DELAY BOOTS DAILY_OR_WEEKLY");
    int shard=stoi(argv[3]),count=stoi(argv[4]),start=stoi(argv[5]),last=stoi(argv[6]);
    int delay=stoi(argv[7]),boots=stoi(argv[8]);
    check(0<=shard&&shard<count&&count<=200,"shards");
    check(start<=last&&delay>=1&&delay<=5&&(boots==12||boots==0),"input controls");
    Input in(argv[1],shard,count);
    string rhythm=argv[9];check(rhythm=="daily"||rhythm=="weekly","rhythm");Runner r(in,argv[2],start,last,delay,boots,rhythm=="weekly");
    for(const auto& f:in.funds)r.run(f);
    r.close();return 0;
} catch(const std::exception& e) {
    std::cerr<<"forecast rejected: "<<e.what()<<'\n';return 1;
}
