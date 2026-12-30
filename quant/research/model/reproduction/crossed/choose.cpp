#include "cross.hpp"
using namespace crossed;
namespace sel=ml08::selective;

struct Historical {
    I decision, visible, asof;
    double e, h, reversed;
};
using History=std::map<int,std::vector<Historical>>;
History read_history(const fs::path& p) {
    Reader f(p,"code,seq,decision,visible,asof,point,anchor,signed_cls,signed_carry,past_nav");
    History records;
    while (f.next()) {
        const int code=f.num(), seq=f.num();
        auto& list=records[code];
        const I dec=f.num<I>(), visible=f.num<I>(), asof=f.num<I>();
        double point=f.num<double>(), anchor=f.num<double>(), cls=f.num<double>(), carry=f.num<double>();
        const auto nav=f.num<double>();
        check(seq==int(list.size()+1) && dec<visible && visible<=asof && dec/1000000<asof/1000000 &&
              (list.empty() || (list.back().visible<visible && list.back().asof<=asof)),"sequence");
        check(ml08::nav_policy::bps(nav,point)==cls && ml08::nav_policy::bps(anchor,nav)==carry,"history value");
        list.push_back({dec,visible,asof,std::abs(cls),std::abs(carry),std::abs(ml08::nav_policy::bps(nav,anchor))});
    }
    return records;
}
double point(const Record& x,const std::vector<Historical>& list) {
    const I now=I(x.date)*1000000+150500;
    check(x.seq>=0 && x.seq<=int(list.size()) && x.n==std::min(x.seq,126),"history index");
    check((!x.seq || list[x.seq-1].asof<=now) &&
          (x.seq==int(list.size()) || list[x.seq].visible>now),"history unlock");
    if (x.n<60) {
        check(!valid(x.q0) && !valid(x.q1),"short history");
        return missing;
    }
    V e,h,u;
    for (int j=x.seq-x.n;j<x.seq;++j) {
        const auto& p=list[j];
        check(p.visible<=now && p.decision<now && p.decision/1000000<x.date,"future residual");
        e.push_back(p.e); h.push_back(p.h); u.push_back(p.reversed);
    }
    check(sel::quantile(std::move(e))==x.q1 && sel::quantile(std::move(h))==x.q0,"unpaired q");
    return sel::quantile(std::move(u));
}
void run(const fs::path& path,const std::string& name,bool write) {
    auto f=[&](std::string ext){return path/(name+ext);};
    auto history=read_history(f(".prior"));
    Reader in(f(".input"),"date,code,board,local,status,quote,release,version,base,known,anchor,cls,lo,hi,n,seq,"
                          "q1,q0,price,sign1,m1,z1,actual");
    std::vector<Record> rows;
    std::map<std::string,I> counts;
    double reciprocal_max=0;
    while (in.next()) {
        auto& x=rows.emplace_back();
        x.date=in.num(); x.code=in.num(); x.board=in.num(); x.local=in.num();
        x.status=in.token(); x.quote=in.token();
        auto release=in.num<I>();
        x.version=in.token(); x.base=in.num();
        auto known=in.num<I>();
        const std::string anchor(in.token()), cls(in.token());
        double lo=in.num<double>(), hi=in.num<double>();
        x.n=in.num(); x.seq=in.num(); x.q1=in.num<double>(); x.q0=in.num<double>();
        const std::string price(in.token());
        auto s1=in.num(); const auto m1=in.num<double>(), z=in.num<double>();
        x.original=in.num();
        const I now=I(x.date)*1000000+150500;
        check(release<now && known<now && x.base<x.date,"future forecast");
        const double alt=point(x,history[x.code]);
        if (valid(alt)) reciprocal_max=std::max(reciprocal_max,std::abs(alt-x.q0));
        x.eligible=x.status=="eligible";
        ++counts["status_"+x.status];
        ++counts["rows"];
        if (!x.eligible) { check(!x.original,"original without eligibility"); continue; }
        check(!price.empty() && x.quote=="positive_volume","qualified quote");
        const auto r=sel::score(cls,lo,hi,price,x.q1);
        check(r.status=="ok" && r.m==m1 && r.sign==s1,"frozen estimate direction");
        x.s1=r.sign; x.z1=r.m/std::max(x.q1,1.);
        check(x.z1==z && x.original==(x.z1>2.),"published Z");
        ++counts["exact_z"];
        if (!x.base || x.n<60 || !valid(x.q0) || !valid(alt)) { ++counts["incomplete_pair"]; continue; }
        x.paired=true;
        const auto value=sel::detail::decimal(sel::detail::normalized(anchor));
        const auto p=sel::detail::decimal(sel::detail::normalized(price));
        x.s0=sel::sign_decimal(price,anchor);
        const auto gap=sel::detail::distance(std::max(value,p),std::min(value,p));
        x.z0=gap/std::max(1.,x.q0); x.z0_alt=gap/std::max(1.,alt);
        check(valid(x.z0) && valid(x.z0_alt) && (x.s0 || x.z0==0),"anchor score");
        counts["reciprocal_q0_delta"]+=alt!=x.q0;
        counts["reciprocal_threshold_delta"]+=(x.z0>2)!=(x.z0_alt>2);
        counts["original"]+=x.original;
        counts["v1_tie"]+=!x.s1;
        counts["v0_tie"]+=!x.s0;
        counts["both_tie"]+=!x.s0 && !x.s1;

    }
    for (int j=0;j<2;++j) {
        std::map<Board,Sample> g;
        for (auto& x : rows) if (j || x.local) g[{x.date,x.board}].push_back(&x);
        for (auto& [key,row] : g) {
            choose(row,j);
            int k0=0,k1=0;
            for (auto x : row) {
                const auto& m=x->chosen[j];
                k0+=m.w0; k1+=m.w1;
                counts[j?"reciprocal_selection_C":"reciprocal_selection_B"]+=m.w0!=m.alternate;
            }
            check(k0==k1 && k0==row[0]->chosen[j].k,"quota");
        }
    }
    if (write) {
        auto status=output(f(".status"));
        status << "key,count\n";
        for (auto& [key,value] : counts) status << key << ',' << value << '\n';
        status << "reciprocal_max_bp," << reciprocal_max << '\n';
        status.close();
        auto dst=output(f(".chosen"));
        dst << header << '\n';
        for (auto& row : rows) emit(dst,row);
        dst.close();
    }
    std::cout << "PASS " << name << " exact q1/q0 and " << counts["exact_z"] << " primary scores\n";
}
int main(int argc,char** argv) try {
    check(argc==3,"cross_choose dry|lock path");
    fs::path root=argv[2];
    std::string mode=argv[1];
    check((mode=="dry" || mode=="lock") && fs::is_regular_file(root/"projection.json") &&
          !fs::exists(root/"answers.json") && !fs::exists(root/"outcomes.json"),"invalid stage");
    for (auto name : {"H24","E21"}) run(root,name,mode=="lock");
    return 0;
} catch (const std::exception& e) {
    std::cerr << "FAILED " << e.what() << '\n';
    return 1;
}
