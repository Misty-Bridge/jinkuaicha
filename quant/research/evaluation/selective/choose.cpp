// V3, step 2. No same-day labels, post hoc event flags or holdings in this process.
#include "io.hpp"

namespace replay {
struct Member {string board,layer;bool verified;};
struct Quote {string status,price;};
using Key=pair<int,string>;
using Ranks=map<string,int>;
struct Candidate {
    string code,board,layer,status;
    int date{};
    rule::Score score;
    bool navready=false,navanswer=false,verified=false,base_ready=false,base_answer=false;
    double q=NA,mae=NA,vol=NA,rcond=NA,risk=NA,inner=NA,diffuse=NA,boot=NA,perm=NA,hull=NA,random=NA;
    bool eligible() const {return status=="eligible";}
};
struct Record {
    const Candidate* item;
    Ranks ranks;
    explicit Record(const Candidate* src):item(src){}
};
struct Gate {
    map<string,Member> universe;
    map<Key,Quote> quotes;
    map<Key,Candidate> locked;
    Gate(const fs::path& scope,const fs::path& prices) {
        File f(scope);
        check(f.cols==Fields{"code","board","rank","stratum","verified"},"scope schema");
        while(f.next()) {
            check(code6(f["code"]) && (f["board"]=="LOF"||f["board"]=="ETF"),"fund schema");
            check(f["stratum"]=="local"||f["stratum"]=="other"||f["stratum"]=="cross","stratum");
            check(f["verified"]=="0"||f["verified"]=="1","verified flag");
            check(universe.emplace(f["code"],Member{f["board"],f["stratum"],f["verified"]=="1"}).second,"duplicate scope");
        }
        File q(prices);
        check(q.cols==Fields{"code","date","status","price"},"quote schema");
        while(q.next()) {
            check(universe.contains(q["code"]),"unknown quote");
            string status=q["status"];
            if(status=="positive_volume")check(pos(q.value("price")),"bad execution");
            else check(q["price"].empty(),"unexpected reference price");
            check(quotes.emplace(Key{stoi(q["date"]),q["code"]},Quote{status,q["price"]}).second,
                  "duplicate quote");
        }
    }
    static double side(int sign,double v,double lo,double hi) {
        if(!pos(v)||!pos(lo)||!pos(hi)||lo>v||v>hi)return NA;
        double up=bp(hi,v),down=bp(v,lo);
        return sign>0?up:sign<0?down:max(up,down);
    }
    void ingest(const fs::path& file,int start,int end) {
        File f(file);
        for(auto forbidden:{"nav","label","close","price","unit_review","event","truth"})
            check(!f.idx.contains(forbidden),"contaminated forecasts");
        while(f.next()) {
            int d=stoi(f["date"]);
            if(d<start||d>end)continue;
            string code=f["code"];
            auto& member=universe.at(code);
            check(member.board==f["board"],"board changed");
            Key k{d,code};
            auto& price=quotes.at(k);
            check(locked.emplace(k,Candidate{}).second,"duplicate decision");
            Candidate& c=locked.at(k);
            c.code=code;c.date=d;c.board=member.board;c.layer=member.layer;c.verified=member.verified;
            c.vol=f.value("vol");c.rcond=f.value("rcond");c.mae=f.value("mae");
            c.q=f.value("q");c.risk=f.value("r");
            c.navready=f["net"]=="ok"||f["net"]=="anchor_limit"||f["net"]=="median_limit";
            c.navanswer=f["net_give"]=="1";
            check(!c.navanswer||c.navready,"invalid nav decision");
            c.random=random_engine(seed(code,d));
            double v=f.value("cls");
            if(!pos(v)){c.status=f["reason"];continue;}
            if(!isfinite(c.q)){c.status="history_short";continue;}
            if(price.status!="positive_volume"){c.status="quote_"+price.status;continue;}
            // Only for the auxiliary zero-width S0 range. Match the decimal scorer's
            // long-double parser before rounding to the endpoint type. The actual
            // point string and the actual lower/upper estimates are never changed.
            const double probe=double(rule::detail::decimal(f["cls"]));
            auto b=rule::score(f["cls"],probe,probe,price.price,c.q);
            check(b.status=="ok","base scoring failed");
            c.base_ready=true;c.base_answer=b.base;
            c.score=rule::score(f["cls"],f.value("lo"),f.value("hi"),price.price,c.q);
            if(c.score.status!="ok"){c.status=c.score.status;continue;}
            check(abs(c.score.s0-b.s0)<1e-9,"point changed");
            check(c.score.s1<=c.score.s0,"negative width");
            c.status="eligible";
            c.inner=side(c.score.sign,v,f.value("ilo"),f.value("ihi"));
            c.hull=side(c.score.sign,v,f.value("hull_lo"),f.value("hull_hi"));
            c.diffuse=f.value("disperse");
            c.boot=f.value("bootstrap");
            c.perm=side(c.score.sign,f.value("placebo"),f.value("plo"),f.value("phi"));
        }
    }
    static double random_engine(uint64_t s) {
        mt19937_64 rng(s);return generate_canonical<double,53>(rng);
    }
    template<typename KeyFn>
    static void order(vector<Record>& data,const string& name,bool nav,KeyFn fun) {
        using Item=pair<double,Record*>;
        vector<Item> ids;
        for(auto& z:data) {
            auto& r=*z.item;
            z.ranks[name]=0;
            if(!(nav?r.navready:r.eligible()))continue;
            double x=fun(r);
            if(isfinite(x))ids.push_back({x,&z});
        }
        sort(ids.begin(),ids.end(),[](auto& a,auto& b){
            return a.first==b.first?a.second->item->code<b.second->item->code:a.first>b.first;
        });
        int rank=0;
        for(auto& i:ids)i.second->ranks[name]=++rank;
    }
    static void ranks(vector<Record>& z) {
        order(z,"s0",false,[](auto& a){return a.score.s0;});
        order(z,"s1",false,[](auto& a){return a.score.s1;});
        order(z,"margin",false,[](auto& a){return a.score.m;});
        order(z,"residual",false,[](auto& a){return -a.q;});
        order(z,"scaled",false,[](auto& a){return a.score.m/max(a.q,1.);});
        order(z,"random",false,[](auto& a){return a.random;});
        order(z,"volatility",false,[](auto& a){return -a.vol;});
        order(z,"condition",false,[](auto& a){return a.rcond;});
        order(z,"boot",false,[](auto& a){return a.score.s0-a.boot;});
        order(z,"dispersion",false,[](auto& a){return a.score.s0-a.diffuse;});
        order(z,"inner",false,[](auto& a){return a.score.s0-a.inner;});
        order(z,"hull",false,[](auto& a){return a.score.s0-a.hull;});
        order(z,"permuted",false,[](auto& a){return a.score.s0-a.perm;});
        order(z,"net_q",true,[](auto& a){return -a.q;});
        order(z,"net_avg",true,[](auto& a){return -a.mae;});
        order(z,"net_vol",true,[](auto& a){return -a.vol;});
        order(z,"net_r",true,[](auto& a){return -a.risk;});
    }
    void write(const fs::path& out) {
        check(!locked.empty()&&fs::create_directory(out),"empty or existing output");
        auto picks=output(out/"choices.csv");
        picks<<"date,board,stratum,code,quote,base_ready,base_answer,status,sign,m,b,s0,s1,positive,answer,navready,navanswer,inner_width,hull_width,permuted_width\n";
        using Pool = tuple<int,string,string>;
        map<Pool,vector<Record>> levels;
        map<int,int> grid;
        for(auto& [key,c]:locked) {
            ++grid[key.first];
            picks<<c.date<<','<<c.board<<','<<c.layer<<','<<c.code<<','<<quotes.at(key).status<<','
                 <<c.base_ready<<','<<c.base_answer<<','<<c.status<<','<<c.score.sign<<','<<c.score.m
                 <<','<<c.score.B<<','<<c.score.s0<<','<<c.score.s1<<','<<c.score.base<<','<<c.score.answer
                 <<','<<c.navready<<','<<c.navanswer<<','<<c.inner<<','<<c.hull<<','<<c.perm<<'\n';
            levels[{c.date,c.board,"all"}].emplace_back(&c);
            levels[{c.date,c.board,c.layer}].emplace_back(&c);
            if(c.verified)levels[{c.date,c.board,"verified"}].emplace_back(&c);
        }
        for(auto [d,n]:grid)check(size_t(n)==universe.size(),"incomplete roster");
        auto ranks_file=output(out/"ranks.csv");
        bool header=true;
        for(auto& [level,z]:levels) {
            auto [day,board,scope]=level;
            ranks(z);
            vector<string> codes;V a,b;
            int n=0,n_pos=0,n_nav=0,n_est=0;
            for(auto& row:z) {
                auto& item=*row.item;
                if(item.eligible()){
                    ++n;codes.push_back(item.code);a.push_back(item.score.s0);b.push_back(item.score.s1);
                    n_pos+=item.score.answer;
                }
                n_nav+=item.navready;
                n_est+=item.navanswer;
            }
            auto base=rule::top(codes,a),trial=rule::top(codes,b);
            int i=0;
            for(auto& row:z) {
                if(header) {
                    ranks_file<<"date,board,scope,code,n,k,variable_n,n_net,give_net,base,bound";
                    for(auto& [name,rank]:row.ranks)ranks_file<<",rank_"<<name;
                    ranks_file<<'\n';header=false;
                }
                int k=n>=5?n*80/100:0;
                auto take=[&](const string& s){return row.ranks.at(s)>0&&row.ranks.at(s)<=k;};
                if(row.item->eligible()) {
                    check(take("s0")==base.at(i)&&take("s1")==trial.at(i),"ranking discrepancy");++i;
                }
                ranks_file<<day<<','<<board<<','<<scope<<','<<row.item->code<<','<<n<<','<<k<<','
                          <<n_pos<<','<<n_nav<<','<<n_est<<','<<take("s0")<<','<<take("s1");
                for(auto& [name,rank]:row.ranks)ranks_file<<','<<rank;
                ranks_file<<'\n';
            }
        }
        picks.close();ranks_file.close();
        cout<<"sealed="<<locked.size()<<" dates="<<grid.size()<<'\n';
    }
};
} // namespace replay
int main(int argc,char** argv) try {
    using namespace replay;
    check(argc>=7,"choose09 SCOPE QUOTES DEST START END ESTIMATES...");
    Gate gate(argv[1],argv[2]);
    for(int i=6;i<argc;++i)gate.ingest(argv[i],stoi(argv[4]),stoi(argv[5]));
    gate.write(argv[3]);return 0;
} catch(const std::exception& e) {
    std::cerr<<"gate rejected: "<<e.what()<<'\n';return 1;
}
