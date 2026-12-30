#include "common.hpp"
#include <random>

int main() try {
    std::mt19937 rng(20261230);
    std::normal_distribution<double> draw;
    Rows data;
    for(int t=1;t<=270;t++){
        double x=.01*draw(rng), y=.01*draw(rng);
        data.push_back({t,t+1,.6*x+.4*y+.0002*draw(rng),
                        {x,x+.0001*draw(rng),y,y+.0001*draw(rng)}});
    }
    // Extremely collinear columns are an explicit failure control on the
    // frozen GCC/libstdc++ generator. Preserve rejection, never mask it as success.
    auto hard=train("test",data,252,257);
    std::cout<<"near duplicate "<<hard.stable.status<<"\n";
    ensure(ok(hard.cls),"hard CLS");
    if(!ok(hard.stable)){
        ensure(hard.stable.w.empty()&&std::isnan(predict(hard,252,data.back().x,1).stable),"false positive");
    }
    for(auto& row:data){
        row.x[1]=row.x[0]+.0025*draw(rng);
        row.x[3]=row.x[2]+.0025*draw(rng);
    }
    Controls a,b;
    auto w=train_controls(a,"test",data,252,257);
    ensure(w.n==251&&ok(w.stable)&&w.stable.w==a.no_time.w,"first week "+w.stable.status+" n="+std::to_string(w.n));
    auto second=train_controls(b,"test",data,257,262,&w);
    ensure(ok(second.stable)&&ok(b.individual)&&ok(b.no_time),"next week");
    ensure(second.version==train("test",data,257,262,&w).version,"direct comparison");
    ensure(second.groups[0]==second.groups[1]&&second.groups[2]==second.groups[3]&&
        second.groups[0]!=second.groups[2],"groups");
    for(auto j:positive(w.stable.w))
        ensure(std::find(b.active.begin(),b.active.end(),j)!=b.active.end(),"missing support");
    auto no_prior=train("test",data,262,267);
    ensure(no_prior.version==train("test",data,262,267,&w).version,"gap");
    ensure(no_prior.version==train("test",data,262,267,nullptr).version,"determinism");
    ensure(train("renamed",data,257,262,&w).version==
           train("renamed",data,257,262).version,"pool reset");
    auto backfilled=data;
    for(auto&r:backfilled)if(r.end<=252)r.visible=252;
    auto cold=train("test",backfilled,252,257);
    ensure(cold.stable.status=="short_cv"&&ok(cold.cls)&&ok(cold.ridge),"backfill");
    ensure(train("test",data,126,131).stable.status=="short","minimum");
    auto masked=data;
    for(auto&r:masked)if(r.visible>257)r.y=6;
    ensure(train("test",masked,257,262,&w).version==second.version,"future labels");
    auto miss=predict(second,257,{0.,NA,0.,0.},1);
    ensure(miss.status=="anchor"&&std::isnan(miss.stable),"missing");
    ensure(predict(second,262,data.back().x,1).status=="anchor","expiry");
    ensure(predict(second,257,data.back().x,0).status=="unavailable","invalid anchor");
    auto same=data;
    for(auto&r:same)r.x.assign(4,r.y);
    auto one=train("one",same,252,257);
    Controls z;
    auto two=train_controls(z,"one",same,257,262,&one);
    ensure(ok(two.stable)&&groups_on(two.groups,z.active)==1&&
           maxdiff(two.stable.w,z.no_time.w)<1.e-9,"constant penalty");
    std::cout<<"smoke ok\n";
    return 0;
} catch(std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
