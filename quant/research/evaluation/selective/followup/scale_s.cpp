// Supplemental diagnostic. Include the exact archived runner and use the same
// ML08 library; no adaptive values are allowed back into calibration or fitting.
#define main archived_forecast_main
#include "replay.cpp"
#undef main
#include "adaptive.hpp"

namespace replay {
bool same(double x,double y) {
    return x==y||(isnan(x)&&isnan(y));
}
void rerun(const Input& in,const Fund& f,File& frozen,ofstream& out,ofstream& tails){
    vector<Row> history;
    deque<Forecast> pending;
    Tape tape;Week w;
    for(size_t i=0;i<in.grid.size();i++){
        const auto& entry=in.grid[i];
        Day day=entry.when;
        int d=date(day);
        Clock now=stamp(day,150500),rel=stamp(sunday(day),180000);
        Clock visible=stamp(day+days(1),80000);
        if(d>=20230101){
            check(frozen.next()&&frozen["code"]==f.code&&stoi(frozen["date"])==d,"grid or key changed");
            if(rel!=w.release) {
                w=train(in.series+"|"+f.code+"|lag1",history,rel,stamp(sunday(day)+days(7),180000),
                        &w,ml08::Config{});
            }
            check(frozen["version"]==w.version&&stoll(frozen["release"])==rel,"version mismatch");
            reveal(tape,pending,in,f,now);tape.update(now);
            auto base=known_anchor(f,in.grid,i,1);
            ml08::Prediction p;
            if(base.reason=="ok"&&w.cls.status=="ok")p=predict(w,now,base.a,base.anchor);
            check(same(base.anchor,frozen.value("anchor"))&&precise(p.cls)==frozen["cls"],"point changed");
            if(pos(p.cls))pending.push_back({now,visible,p.cls,base.anchor,base.offset,i});
            bool valid=frozen["reason"]=="ok";
            if(valid)check(same(p.lo,frozen.value("lo"))&&same(p.hi,frozen.value("hi"))&&
                           same(p.inner_lo,frozen.value("ilo"))&&same(p.inner_hi,frozen.value("ihi")),
                           "original envelope changed");
            auto& s=tape.weekly;
            check(same(s.q,frozen.value("q"))&&same(s.qH,frozen.value("qh"))&&
                  same(s.mae,frozen.value("mae"))&&same(s.lower,frozen.value("log_low"))&&
                  same(s.upper,frozen.value("log_high"))&&s.n==stoul(frozen["q_n"]),"calibration drift");
            if(d>=20240101&&valid){
                auto z=rule::adaptive(w,base.a,base.anchor,0.,1.,p);
                if(z.status=="ok"){
                    check(z.pool_lo==frozen.value("hull_lo")&&z.pool_hi==frozen.value("hull_hi"),"hull");
                    check(z.joint_lo>=p.lo&&z.joint_hi<=p.hi&&z.joint_lo<=p.inner_lo&&
                        z.joint_hi>=p.inner_hi,"intersection invalid");
                }
                out<<d<<','<<f.code<<','<<w.version<<','<<precise(p.cls)<<','<<s.q<<','<<z.status
                   <<','<<z.lo<<','<<z.hi<<','<<z.joint_lo<<','<<z.joint_hi<<','<<z.rows<<','
                   <<(z.pool_lo==p.lo)<<','<<(z.pool_hi==p.hi)<<'\n';
                if(s.n>=60) {
                    V signed_bp;
                    for(auto& x:tape.errors)signed_bp.push_back(x.log_true_minus_hat);
                    sort(signed_bp.begin(),signed_bp.end());
                    tails<<d<<','<<f.code<<','<<s.n<<',';
                    numbers(tails,signed_bp);tails<<'\n';
                }
            }
        }
        auto cur=f.ledger.find(day);
        auto y=cur!=f.ledger.end()&&cur->second.adjacent?cur->second.change:NA;
        history.push_back({stamp(day,150000),visible,y,entry.x});
    }
}
}
int main(int argc,char** argv) try {
    using namespace replay;
    check(argc==6,"adapt_replay ESTIMATES DEST SHARD TOTAL POOL");
    Input input(argv[5],stoi(argv[3]),stoi(argv[4]));File frozen(argv[1]);
    fs::path folder(argv[2]);check(fs::create_directory(folder),"existing folder");
    auto out=output(folder/"adaptive.csv"),tails=output(folder/"archive.csv");
    out<<"date,code,version,cls,q,status,adaptive_lo,adaptive_hi,joint_lo,joint_hi,ncuts,flat_lo,flat_hi\n";
    tails<<"date,code,n,residuals\n";
    for(auto& f:input.funds)rerun(input,f,frozen,out,tails);
    check(!frozen.next(),"extra rows");out.close();tails.close();
    std::cout<<"original versions, predictions, anchors, envelopes and error history checked\n";return 0;
} catch(const std::exception& e) {
    std::cerr<<"adaptive replay refused: "<<e.what()<<'\n';return 1;
}
