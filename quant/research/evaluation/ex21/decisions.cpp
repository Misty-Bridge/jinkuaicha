#include "scores.hpp"

namespace ext {
namespace {
struct Identity {string board;int size;bool unseen;};
struct Quote {string reason,amount;};
struct Candidate {
    string code;
    bool eligible=false,unseen=false;
    // Ascending order on all six criteria, before any display rounding.
    array<double,6> criteria{};
    array<int,6> rank{};
};
struct Counts {
    int n=0,k=0,k20=0;
    size_t rows=0;
};
Counts rank_panel(vector<Candidate>& panel,const string& scope,int d,ostream& result){
    vector<Candidate*> selected;
    for(auto& x:panel){
        x.rank.fill(0);
        if((scope=="R"||x.unseen)&&x.eligible)selected.push_back(&x);
    }
    Counts stats;stats.n=int(selected.size());
    if(stats.n>=5){
        stats.k=count_if(selected.begin(),selected.end(),[](auto p){return -p->criteria[0]>2.;});
        stats.k20=stats.n/5;
    }
    for(size_t j=0;j<6;++j){
        sort(selected.begin(),selected.end(),[=](auto a,auto b){
            double x=a->criteria[j],y=b->criteria[j];
            return x==y?a->code<b->code:x<y;
        });
        for(int k=0;k<stats.n;++k)selected[k]->rank[j]=k+1;
    }
    for(auto& x:panel)if(scope=="R"||x.unseen){
        ++stats.rows;
        bool z=x.eligible&&-x.criteria[0]>2.;
        need((x.rank[0]>0&&x.rank[0]<=stats.k)==(z&&stats.n>=5),"quota differs from trigger");
        result<<d<<','<<x.code<<','<<scope<<','<<stats.n<<','<<stats.k<<','<<stats.k20;
        for(int k:x.rank)result<<','<<k;
        result<<','<<z;
        for(auto j:{1,3,2})result<<','<<(x.eligible&&x.criteria[j]<=.05);
        result<<'\n';
    }
    return stats;
}
} // namespace

void stage_c(const fs::path& a,const fs::path& b,const fs::path& members,const fs::path& quotes,const fs::path& out){
    map<string,Identity> names;
    File roster(members,"code,board,size_rank,u");
    while(roster.next()){
        string code=roster["code"],group=roster["board"];
        int rank=roster.count("size_rank");
        need(six(code)&&board(group)&&rank>0&&
             (roster["u"]=="0"||roster["u"]=="1"),"bad identity");
        need(names.emplace(code,Identity{group,rank,roster["u"]=="1"}).second,"duplicate member");
    }
    map<Key,Quote> prices;
    File frozen(quotes,"code,date,status,price");
    while(frozen.next()){
        auto key=frozen.key();const auto& status=frozen["status"];
        need(names.contains(key.second)&&label(status),"quote identity");
        if(status=="positive_volume"){
            need(positive(frozen.value("price")),"nonpositive close");
            (void)original::detail::normalized(frozen["price"]);
        }else need(frozen["price"].empty(),"reference quote exposed");
        need(prices.emplace(key,Quote{status,frozen["price"]}).second,"duplicate transaction");
    }
    auto ledger=history(a);
    File rows(a/"rows.csv",rows_header),forest(b/"forest.csv",tail_header());
    size_t repaired=0;
    auto prior=read_global(b/"mean.csv",repaired);
    fresh(out);
    auto chosen=output(out/"choices.csv"),ranks=output(out/"ranks.csv");
    chosen<<chosen_header<<'\n';ranks<<ranks_header<<'\n';
    map<string,vector<Candidate>> panels;
    Key last{};
    size_t count=0,eligible=0,parity=0,days=0,summed=0;
    auto close_day=[&](){
        size_t total=0;
        for(auto& [group,panel]:panels){
            for(auto scope:{"R","U"}){
                auto stats=rank_panel(panel,scope,last.first,ranks);
                if(string_view(scope)=="R")total+=stats.rows;
                summed+=stats.rows;
            }
        }
        need(total==names.size(),"incomplete decision day");panels.clear();++days;
    };
    while(rows.next()){
        auto key=rows.key();auto& [d,code]=key;
        need(key>last&&forest.next()&&forest.key()==key,"unaligned distributions");
        if(last.first&&last.first!=d)close_day();
        last=key;++count;
        auto& member=names.at(code);auto& quote=prices.at(key);
        need(rows["board"]==member.board,"board mismatch");
        auto window=disclose(ledger,rows,key);
        string status=forest["status"];
        auto q=rows.value("q");
        double m=absent,z=absent,t=absent,g=absent,w=absent,s0=absent,h=absent;
        int sign=0;
        Candidate x;x.code=code;x.unseen=member.unseen;
        if(status=="source_invalid")status=rows["reason"];
        else if(status=="ok"){
            if(quote.reason!="positive_volume")status="quote_"+quote.reason;
            else {
                auto s=original::score(rows["cls"],rows.value("lo"),rows.value("hi"),quote.amount,q);
                need(s.status=="ok","invalid V3-S score");
                sign=s.sign;m=s.m;
                if(!sign){status="at_par";++parity;}
                else{
                    status="eligible";++eligible;
                    auto p=read_prob(forest.row,3,repaired);
                    z=m/scale(q);t=tail(window,sign,m);g=interpolate(p,sign,z);
                    w=.5*(t+g);s0=m-q;h=.5*(t+interpolate(prior,sign,z));
                    x.criteria={-z,t,w,g,-s0,h};x.eligible=true;
                    for(auto u:x.criteria)need(isfinite(u),"nonfinite rank score");
                }
            }
        }else need(status=="feature_invalid"||status=="history_short","unknown forest status");
        need((status=="eligible")==x.eligible,"invalid state");
        panels[member.board].push_back(move(x));
        chosen<<d<<','<<code<<','<<member.board<<','<<member.size<<','<<member.unseen<<','<<rows["lag"]<<','
              <<rows["base_date"]<<','<<rows["reason"]<<','<<forest["status"]<<','<<quote.reason<<','<<quote.amount
              <<','<<status<<','<<sign<<','<<m<<','<<q<<','<<z<<','<<t<<','<<g<<','<<w<<','<<s0<<','<<h<<'\n';
    }
    need(count&&!forest.next()&&count==prices.size()&&!repaired,"additional data or unlocked scores");
    close_day();chosen.close();ranks.close();
    cout<<"C rows="<<count<<" eligible="<<eligible<<" at_par="<<parity<<" days="<<days<<" rank_rows="<<summed<<'\n';
}
} // namespace ext
