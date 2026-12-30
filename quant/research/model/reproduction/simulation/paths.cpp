#include "common.hpp"
#include <array>
#include <numbers>
#include <random>
#include <sys/resource.h>

namespace {
constexpr int p=12,train_days=252,weeks=12,days=train_days+5*weeks;
constexpr unsigned seed0=20261230;
const Cols true_groups={0,0,0,1,1,1,2,2,2,3,3,3};
struct Shock {
    std::array<double,4> group;
    std::array<double,p> asset;
    double error;
};
using Path=std::array<Shock,days>;
Path generate(unsigned seed){
    std::mt19937 rng(seed);
    std::normal_distribution<double> z;
    Path path;
    for(auto& d:path){
        for(auto&x:d.group)x=z(rng);
        for(auto&x:d.asset)x=z(rng);
        d.error=z(rng);
    }
    return path;
}
struct Scenario {
    std::string id;
    double rho=.97,noise=.002;
    int window=252,lag=1;
    bool slow=true;
};
V truth(const Scenario& s,int t){
    double d=s.slow?.06*std::sin(2*std::numbers::pi*t/200):0;
    if(s.id=="jump"&&t>=282)d=-.35;
    V w(p,0.);
    w[s.id=="within"&&t>=282?1:0]=.50+d;
    w[3]=.32-d;w[6]=.18;
    return w;
}
Row sample(const Scenario& s,const Shock& d,int t,const V& w){
    V x(p);
    for(int j=0;j<p;j++)
        x[j]=.012*(std::sqrt(s.rho)*d.group[j/3]+std::sqrt(1-s.rho)*d.asset[j]);
    Clock end=(t+1)*100+10;
    return {end,end+100*s.lag,dot(x,w)+s.noise*d.error,x};
}
double tv(const V& a,const V& b,const Cols* g=nullptr){
    if(a.empty()||b.empty())return NA;
    ensure(int(a.size())==p&&int(b.size())==p,"weights");
    std::array<double,p> total{};
    for(int i=0;i<p;++i)total[g?g->at(i):i]+=a[i]-b[i];
    double out=0;
    for(double x:total)out+=std::abs(x);
    return out/2;
}
bool regrouped(const Cols& now,const Cols& prev){
    if(prev.empty())return false;
    for(int i=0;i<p;i++)for(int j=0;j<i;j++)
        if((now[i]==now[j])!=(prev[i]==prev[j]))return true;
    return false;
}
struct Candidate {
    const char* id;
    const Fit& fit;
    const V& prior;
    const Week& model;
    const Controls& support;
};
struct Output{
    std::ofstream meta,weights,tests;
    double maxIdentity=0,maxNeg=0;
    int check=0;
    explicit Output(const std::string& d):meta(d+"weeks.csv"),weights(d+"models.csv"),tests(d+"days.csv"){
        meta<<"scene,path,seed,week,release,version,n,cls,lasso,stable,alpha,lambda,fresh,union,positive,clusters,support_clusters,cold,regroup,active_change,moved,groups,selection,live_prior\n";
        weights<<"scene,path,week,method,status,alpha,lambda,version,iterations,mse,r2,gap,column_turn,group_turn,learned_turn,weights,prior,support\n";
        tests<<"scene,path,week,t,truth,y,cls,stable,no_time,individual,full,fresh_only,individual_path,off_path,roll_cls,roll_stable,roll_no_time,roll_individual,roll_full,roll_fresh_only,roll_individual_path,roll_off_path\n";
        for(auto o:{&meta,&weights,&tests})*o<<std::setprecision(17);
    }
    void finish() {
        ensure(meta&&weights&&tests,"write");
        ensure(maxNeg<1e-8&&maxIdentity<1e-9,"identity tolerance");
        std::cout<<"daily_identity_count "<<check<<" max_error_bp "<<maxIdentity<<" max_negative_control "<<maxNeg<<'\n';
    }
};
// The observed panel and the known data-generating truth are separate. Missing
// labels affect future learning, never the independently available scoring copy.
void experiment(const Scenario&s,unsigned rep,const Path& path,Output& out){
    Rows observed;
    std::vector<V> true_w;
    V y;
    for(int t=0;t<days;t++){
        true_w.push_back(truth(s,t));
        auto row=sample(s,path[t],t,true_w.back());
        y.push_back(row.y);
        if(s.id=="late"&&(t+1)%17==0)row.y=NA;
        observed.push_back(row);
    }
    Config cfg;cfg.window=s.window;
    Config icfg=cfg;icfg.group=false;
    std::string id=s.id+"-"+std::to_string(rep);
    Week prev,prev_i,prev_off;
    for(int week=0;week<weeks;week++){
        const int cut=train_days+5*week;
        const Clock r=100*cut+50,u=r+500;
        Rows history(observed.begin(),observed.begin()+cut);
        Controls c,ci,co;
        auto w=train_controls(c,id,history,r,u,&prev,cfg);
        auto wi=train_controls(ci,id+"-unit",history,r,u,&prev_i,icfg);
        auto wo=train_controls(co,id+"-off",history,r,u,&prev_off,cfg);
        // Carry only the independently fitted zero-time solution into next week.
        if(ok(wo.stable))wo.stable=co.no_time;
        ensure(w.n==int(used_rows(history,r,s.window).size()),"training mask");
        if(rep==0&&week==0){
            auto poisoned=observed;
            for(auto& item:poisoned)if(item.visible>r||item.end>r)item.y=19;
            ensure(train(id,poisoned,r,u,&prev,cfg).version==w.version,"delayed leak");
        }
        if(ok(w.cls))ensure(w.n>=126,"minimum");
        if(ok(w.stable)){
            ensure(ok(c.no_time)&&ok(c.individual),"paired controls");
            ensure(!c.active.empty(),"empty");
        }
        Cols all(p);std::iota(all.begin(),all.end(),0);
        int k=groups_on(w.groups,all),ks=groups_on(w.groups,c.active);
        bool switched=ok(w.stable)&&positive(w.stable.w)!=positive(c.no_time.w);
        double moved=ok(w.stable)?maxdiff(w.stable.w,c.no_time.w):NA;
        if(ok(w.stable)&&(ks==1||w.lambda==0))out.maxNeg=std::max(out.maxNeg,moved);
        if(ok(w.stable)&&k==p)out.maxNeg=std::max(out.maxNeg,maxdiff(w.stable.w,c.individual.w));
        std::string tag=s.id+","+std::to_string(rep)+","+std::to_string(week+1)+",";
        out.meta<<s.id<<','<<rep<<','<<(seed0+rep)<<','<<week+1<<','<<r<<','<<w.version<<','<<w.n<<','
                <<w.cls.status<<','<<w.lasso.status<<','<<w.stable.status<<','<<w.alpha<<','<<w.lambda<<','
                <<c.fresh<<','<<c.active.size()<<','<<positive(w.stable.w).size()<<','<<k<<','<<ks<<','
                <<!ok(prev.stable)<<','<<regrouped(w.groups,prev.groups)<<','<<switched<<','<<(moved>=1e-9)
                <<','<<pack(w.groups)<<','<<pack(c.active)<<','<<pack(prev.stable.w)<<'\n';
        Candidate methods[]={{"cls",w.cls,prev.cls.w,w,c},{"stable",w.stable,prev.stable.w,w,c},
            {"no_time",c.no_time,prev.stable.w,w,c},{"individual",c.individual,prev.stable.w,w,c},
            {"full",c.full,prev.stable.w,w,c},{"fresh_only",c.fresh_only,prev.stable.w,w,c},
            {"individual_path",wi.stable,prev_i.stable.w,wi,ci},{"off_path",wo.stable,prev_off.stable.w,wo,co}};
        for(auto& m:methods){
            auto& f=m.fit;
            auto& q=m.model;
            auto support=m.support.active;
            std::string name=m.id;
            if(name=="full"||name=="cls")support=all;
            if(name=="fresh_only")support.resize(m.support.fresh);
            double l=name=="no_time"||name=="off_path"||name=="cls"?0:q.lambda;
            out.weights<<tag<<name<<','<<f.status<<','<<(name=="cls"?NA:q.alpha)<<','<<l<<','<<q.version<<','
                <<f.iterations<<','<<f.mse<<','<<f.r2<<','<<f.gap<<','<<tv(f.w,m.prior)<<','
                <<tv(f.w,m.prior,&true_groups)<<','<<tv(f.w,m.prior,&w.groups)<<','<<pack(f.w)<<','
                <<pack(m.prior)<<','<<pack(support)<<'\n';
        }
        for(int t=cut;t<cut+5;t++){
            V vals,group_errors;
            auto& now=observed[t];
            auto deployed=predict(w,now.end,now.x,1);
            for(auto&m:methods){
                vals.push_back(ok(m.fit)?1+dot(m.fit.w,now.x):NA);
                group_errors.push_back(tv(m.fit.w,true_w[t],&true_groups));
            }
            if(ok(w.cls))ensure(std::abs(vals[0]-deployed.cls)<1e-14,"API CLS");
            if(ok(w.stable))ensure(std::abs(vals[1]-deployed.stable)<1e-14,"API stable");
            if(vals[1]>0&&1+y[t]>0)for(size_t j=0;j<vals.size();j++)if(j!=1&&vals[j]>0){
                double e=std::log(vals[j]/(1+y[t])),b=std::log(vals[1]/vals[j]);
                double benefit=e*b<0?2*std::min(std::abs(e),std::abs(b)):0;
                double diff=std::abs(e)-std::abs(std::log(vals[1]/(1+y[t])));
                out.maxIdentity=std::max(out.maxIdentity,1e4*std::abs(diff-benefit+std::abs(b)));
                ++out.check;
            }
            out.tests<<tag<<t<<','<<pack(true_w[t])<<','<<y[t];
            for(double x:vals)out.tests<<','<<x;
            for(double x:group_errors)out.tests<<','<<x;
            out.tests<<'\n';
        }
        prev=std::move(w);prev_i=std::move(wi);prev_off=std::move(wo);
    }
}
}
int main(int argc,char**argv)try{
    ensure(argc==2,"argument: new output directory");
    const Scenario scenes[]={{"high"},{"low",.4},{"constant",.97,.002,252,1,false},
        {"jump",.97,.002,252,1,false},{"within",.97,.002,252,1,false},
        {"short",.97,.002,140},{"late",.97,.002,252,10},{"noise",.97,.005}};
    Output output(std::string(argv[1])+"/");
    double start=now_ms();
    for(unsigned rep=0;rep<64;rep++){
        Path path=generate(seed0+rep);
        for(auto&s:scenes)experiment(s,rep,path,output);
        if((rep+1)%8==0)std::cout<<"paths "<<rep+1<<" elapsed_ms "<<now_ms()-start<<std::endl;
    }
    output.finish();
    rusage ru;getrusage(RUSAGE_SELF,&ru);
    std::cout<<"peak_kib "<<ru.ru_maxrss<<"\n";
}catch(std::exception&e){std::cerr<<e.what()<<'\n';return 1;}
