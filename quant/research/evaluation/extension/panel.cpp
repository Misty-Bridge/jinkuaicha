// Frozen weekly model -> blind marks -> outcomes. No price or holdings path.
#include "model.hpp"
#include "index.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <numeric>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace std;
using namespace std::chrono;
using namespace ml08;
namespace fs = std::filesystem;

void require(bool ok, const char* why) {
    if (!ok) throw runtime_error(why);
}

using Fields = vector<string>;

Fields split(string line) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    Fields out;
    size_t start = 0;
    for (;;) {
        auto p = line.find(',', start);
        out.emplace_back(line.substr(start, p-start));
        if (p == string::npos) return out;
        start = p+1;
    }
}

int date(sys_days t) {
    year_month_day d(t);
    return int(d.year())*10000+int(unsigned(d.month()))*100+int(unsigned(d.day()));
}

Clock stamp(sys_days t, int time) {return Clock(date(t))*1000000+time;}

double number(const string& s) {
    if (s.empty()) return NA;
    size_t n = 0;
    double v = stod(s,&n);
    require(n==s.size() && isfinite(v),"invalid numeric field");
    return v;
}
bool valid(const V& x) {
    return !x.empty() && all_of(x.begin(),x.end(),[](double v){return isfinite(v) && v > -1 && v<1e5;});
}

struct Market {
    sys_days day;
    V x;
    bool complete;
};

struct Design {
    vector<Market> rows;
    vector<size_t> permutation;
    string series;
    Design(const string& key) {
        ifstream table(key+".csv");
        ifstream pool(key+"_pool.csv");
        string line;
        getline(table,line);
        auto columns=split(line);
        require(columns.size()>1 && columns.front()=="date","market schema");
        getline(pool,line);
        map<string,vector<size_t>> groups;
        set<string> unique_ids;
        series="SIX-A|20261230|"+key;
        while (getline(pool,line)) {
            auto a=split(line);
            require(a.size()==2 && unique_ids.insert(a[0]).second,"pool schema");
            size_t j=permutation.size();
            require(columns.at(j+1)==a[0],"pool order");
            permutation.push_back(j);
            groups[a[1]].push_back(j);
            series+="|"+a[0]+":"+a[1];
        }
        require(columns.size()==permutation.size()+1,"pool length");
        // One fixed within-class permutation for every code and date.
        mt19937_64 rng(20261230);
        for (auto& [k,idxs]:groups) {
            for (size_t i=idxs.size(); i>1; --i)
                swap(permutation[idxs[i-1]], permutation[idxs[rng()%i]]);
        }
        while (getline(table,line)) {
            auto a=split(line);
            require(a.size()==columns.size(),"market row size");
            auto d=idx::civil_day(a.at(0));
            require(rows.empty() || rows.back().day<d,"market order");
            V values;
            for(size_t i=1;i<a.size();i++) values.push_back(number(a[i]));
            bool ok=valid(values);
            rows.push_back({d,move(values),ok});
        }
        require(rows.size()>=126,"short market");
    }
};

struct Nav {
    double nav,ret;
    bool regular;
};
using Ledger=map<sys_days,Nav>;
struct Fund {string code,board; Ledger history;};

vector<Fund> read_funds(int shard,int count,int maximum) {
    ifstream list("list.txt");
    map<string,size_t> index;
    set<string> seen;
    vector<Fund> funds;
    int pos=0;
    for(string c,k;list>>c>>k;) {
        require(seen.insert(c).second && c.size()==6 && c.find_first_not_of("0123456789")==string::npos,"universe");
        require(k=="ETF" || k=="LOF","board");
        if(pos++%count!=shard || (maximum && int(funds.size())>=maximum)) continue;
        index[c]=funds.size();
        funds.push_back({c,k,{}});
    }
    require(!funds.empty(),"empty shard");
    ifstream nav("nav.csv");
    string line;
    getline(nav,line);
    require(line.starts_with("code,date,nav,return_pct,adjusted_nav,event,"),"nav schema");
    while(getline(nav,line)) {
        auto found=index.find(line.substr(0,6));
        if(found==index.end()) continue;
        auto a=split(line);
        require(a.size()==10 && a[0]==found->first,"nav fields");
        Nav item{number(a[2]),number(a[3])/100.,a[5]=="none"};
        require(item.nav>0 && (!isfinite(item.ret) || item.ret>-1),"nav domain");
        require(funds[found->second].history.emplace(idx::civil_day(a[1]),item).second,"duplicate nav");
    }
    return funds;
}

using Methods=array<const Fit*,12>;
constexpr const char *names[]={"cls","stable","single","equal","ewls","lasso","ridge","shrink","off","unit","dense","fresh"};
Methods methods(const Week& w,const Controls& c) {
    return {&w.cls,&w.stable,&w.single,&w.equal,&w.ewls,&w.lasso,&w.ridge,&w.shrink,
            &c.no_time,&c.individual,&c.full,&c.fresh_only};
}

struct Export {
    ofstream weekly,marks,labels,weights;
    explicit Export(const fs::path& folder) {
        require(fs::create_directory(folder),"output directory exists or unavailable");
        weekly.open(folder/"weeks.csv");
        marks.open(folder/"marks.csv");
        labels.open(folder/"labels.csv");
        weights.open(folder/"weights.csv");
        for (auto p:{&weekly,&marks,&labels,&weights}) {
            p->exceptions(ios::failbit|ios::badbit);
            *p<<setprecision(17);
        }
        weekly<<"code,release,until,version,prior,raw,n,first_cv,train_last,available_last,cold,alpha,lambda,union_size,fresh_size,group_count,group_largest,inner,outer,epsilon,track_mse,r2";
        marks<<"code,board,date,release,version,prior_date,anchor,market_ok,cls_lo,cls_hi,inner_lo,inner_hi,placebo_cls,placebo_lo,placebo_hi,inner_sd";
        labels<<"code,date,nav,visible,flag\n";
        weights<<"code,release,version,groups,support";
        for(auto name:names) {
            weekly<<','<<name<<"_state,"<<name<<"_gap,"<<name<<"_steps";
            marks<<','<<name;
            weights<<','<<name;
        }
        weekly<<'\n';marks<<'\n';weights<<'\n';
    }
    void close() {
        for(auto p:{&weekly,&marks,&labels,&weights})p->close();
    }
};

void indices(ostream& out,const vector<int>& id) {
    for(size_t i=0;i<id.size();++i) {
        if(i)out<<';';
        out<<id[i];
    }
}

void sparse(ostream& out,const Fit& fit,size_t dim) {
    if(fit.status!="ok")return;
    require(fit.w.size()==dim,"weight dimension");
    require(abs(accumulate(fit.w.begin(),fit.w.end(),0.)-1.)<=1e-10,"weight sum");
    bool next=false;
    for(size_t j=0;j<dim;j++) {
        auto v=fit.w[j];
        require(isfinite(v) && v>=-1e-10,"weight value");
        if(v!=0) {
            if(next)out<<';';
            out<<j<<':'<<v;
            next=true;
        }
    }
}

struct Runner {
    const Design& design;
    Export& out;
    int start,finish,cut;
    bool verify;
    Config cfg;
    size_t fits=0,observations=0;
    Week fit(const string& code,const vector<Row>& history,const Week& prior,
             Clock rel,Clock until,Controls& ctl) {
        vector<const Row*> allowed;
        size_t raw=min(history.size(),size_t(cfg.window));
        Clock last=0;
        for(size_t j=history.size()-raw;j<history.size();++j) {
            const auto& r=history[j];
            require(r.end<rel && r.visible>=r.end,"training clocks");
            if(r.visible<=rel && isfinite(r.y) && valid(r.x)) {
                allowed.push_back(&r);
                last=max(last,r.visible);
            }
        }
        Clock first_cv=allowed.size()>=42 ? allowed[allowed.size()-42]->end : 0;
        bool blocked=first_cv<=(Clock(cut)*1000000+235959);
        bool cold=prior.until!=rel || prior.stable.status!="ok";
        string series=design.series+"|"+code;
        Week w;
        if(!blocked) {
            w=train_controls(ctl,series,history,rel,until,&prior,cfg);
            ++fits;
            require(w.n==int(allowed.size()),"training count");
            if(verify) {
                auto b=train(series,history,rel,until,&prior,cfg);
                require(w.version==b.version && w.stable.w==b.stable.w && w.cls.w==b.cls.w &&
                        w.inner==b.inner && w.outer==b.outer && w.groups==b.groups,"reference replay");
            }
        }else{
            w.release=rel;w.until=until;w.n=int(allowed.size());
            w.cls.status=w.stable.status="screen_overlap";
        }
        if(w.stable.status=="ok") {
            require(w.version.size()==64 && w.alpha>=0 && w.lambda>=0,"invalid trained state");
            require(!cold || w.lambda==0,"cold start time penalty");
            if(w.lambda==0 && ctl.no_time.status=="ok")
                require(w.stable.w==ctl.no_time.w,"null penalty mismatch");
        }
        map<int,int> mass;
        int largest=0;
        for(int j:w.groups)largest=max(largest,++mass[j]);
        auto& log=out.weekly;
        log<<code<<','<<rel<<','<<until<<','<<w.version<<','<<(cold?"":prior.version)<<','<<raw<<','<<w.n<<','
           <<first_cv<<','<<(allowed.empty()?0:allowed.back()->end)<<','<<last<<','<<cold<<','<<w.alpha<<','
           <<w.lambda<<','<<ctl.active.size()<<','<<ctl.fresh<<','<<mass.size()<<','<<largest<<','
           <<w.inner.size()<<','<<w.outer.size()<<','<<w.epsilon<<','<<w.cls.mse<<','<<w.cls.r2;
        auto& weights=out.weights;
        weights<<code<<','<<rel<<','<<w.version<<',';
        indices(weights,w.groups);weights<<',';indices(weights,ctl.active);
        for(auto f:methods(w,ctl)) {
            log<<','<<f->status<<','<<f->gap<<','<<f->iterations;
            weights<<',';
            sparse(weights,*f,design.permutation.size());
        }
        log<<'\n';weights<<'\n';
        return w;
    }
    void score(const Fund& f,const Market& market,sys_days prev,double anchor,const Week& w,const Controls& ctl) {
        auto asof=stamp(market.day,150500);
        require(asof>=w.release && asof<w.until,"expiry");
        auto y=predict(w,asof,market.x,anchor);
        V shuffled;
        for(auto j:design.permutation)shuffled.push_back(market.x.at(j));
        auto placebo=predict(w,asof,shuffled,anchor);
        double spread=NA;
        if(isfinite(y.cls) && w.inner.size()>1) {
            double m=0,m2=0,n=0;
            for(const auto& b:w.inner){
                double r=inner_product(b.begin(),b.end(),market.x.begin(),0.);
                ++n;double dx=r-m;m+=dx/n;m2+=dx*(r-m);
            }
            spread=sqrt(m2/(n-1))*1e4;
        }
        auto& pred=out.marks;
        pred<<f.code<<','<<f.board<<','<<date(market.day)<<','<<w.release<<','<<w.version<<','<<date(prev)
            <<','<<anchor<<','<<market.complete<<','<<y.lo<<','<<y.hi<<','<<y.inner_lo<<','<<y.inner_hi
            <<','<<placebo.cls<<','<<placebo.lo<<','<<placebo.hi<<','<<spread;
        for(auto method:methods(w,ctl)) {
            double value=NA;
            if(market.complete && anchor>0 && method->status=="ok") {
                require(method->w.size()==market.x.size(),"prediction dimension");
                double r=inner_product(market.x.begin(),market.x.end(),method->w.begin(),0.);
                value=anchor*(1+r);
                require(value>0 && isfinite(value),"prediction domain");
                if(method==&w.cls)require(value==y.cls,"CLS disagreement");
                if(method==&w.stable && isfinite(y.cls))require(value==y.stable,"stable disagreement");
            }
            pred<<','<<value;
        }
        pred<<'\n';++observations;
    }
    void process(const Fund& f) {
        vector<Row> history;
        Week w;Controls ctl;
        sys_days prev{};
        for(const auto& row:design.rows) {
            auto day=row.day;
            int t=date(day);
            if(t>finish)break;
            auto sunday=day-days(weekday(day).c_encoding());
            auto rel=stamp(sunday,180000);
            auto last=f.history.find(prev);
            if(t>=start) {
                if(w.release!=rel) {
                    ctl={};
                    w=fit(f.code,history,w,rel,stamp(sunday+days(7),180000),ctl);
                }
                // Nothing below the next line is consulted to form this day's mark.
                score(f,row,prev,last==f.history.end()?NA:last->second.nav,w,ctl);
            }
            auto cur=f.history.find(day);
            bool adjacent=last!=f.history.end() && cur!=f.history.end() && next(last)==cur;
            auto visible=stamp(day+days(1),80000);
            if(t>=start) {
                string reason=cur==f.history.end()?"missing":!adjacent?"gap":!cur->second.regular?"event":"ok";
                out.labels<<f.code<<','<<t<<','<<(cur==f.history.end()?NA:cur->second.nav)
                          <<','<<visible<<','<<reason<<'\n';
            }
            history.push_back({stamp(day,150000),visible,adjacent?cur->second.ret:NA,row.x});
            prev=day;
        }
    }
};
}

int main(int argc,char** argv) try {
    if(argc!=10) {
        cerr<<"panel09 POOL OUTPUT SHARD COUNT FIRST LAST SCREEN MAX_FUNDS VERIFY\n";return 2;
    }
    int shard=stoi(argv[3]),n=stoi(argv[4]);
    require(n>=1 && n<=200 && shard>=0 && shard<n,"shard");
    auto begin=steady_clock::now();
    Design design(argv[1]);
    auto funds=read_funds(shard,n,stoi(argv[8]));
    Export out(argv[2]);
    Runner run{design,out,stoi(argv[5]),stoi(argv[6]),stoi(argv[7]),stoi(argv[9])!=0,{}};
    for(const auto& f:funds)run.process(f);
    out.close();
    cout<<"funds="<<funds.size()<<" weeks="<<run.fits<<" records="<<run.observations
        <<" elapsed="<<duration<double>(steady_clock::now()-begin).count()<<'\n';
    return 0;
} catch(const exception& e) {
    cerr<<"replay rejected: "<<e.what()<<'\n';return 1;
}
