// Standalone OFFLINE diagnostic. Reuses the exact frozen face solver in a
// distinct translation unit, with no linkage into the production scorer.
#include "../model.cpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <set>

namespace {
using namespace ml08;
struct Side {
    double inside, outside;
    D witness;
    int calls=0;
    bool failed=false;
};
struct Input {
    std::string id;
    int n=0,p=0;
    Clock release=0;
    double anchor=0,dividend=0,split=0,point=0,lo=0,hi=0,in_lo=0,in_hi=0;
    V w,a;
    std::vector<Row> rows;
    double value(double r) const { return (anchor*(1+r)-dividend)/split; }
};
bool read(std::istream& s,Input& e) {
    if(!(s>>e.id))return false;
    if(e.id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789-.")!=std::string::npos)
        throw std::invalid_argument("id");
    if(!(s>>e.n>>e.p>>e.release>>e.anchor>>e.dividend>>e.split>>e.point>>e.lo>>e.hi>>e.in_lo>>e.in_hi)||
       e.n<126||e.n>252||e.p<1||e.p>512)throw std::invalid_argument("header");
    e.w.resize(e.p);e.a.resize(e.p);e.rows.resize(e.n);
    for(auto& x:e.w)s>>x;
    for(auto& x:e.a)s>>x;
    for(auto& row:e.rows){
        s>>row.end>>row.visible>>row.y;
        row.x.resize(e.p);
        for(double& x:row.x)s>>x;
    }
    if(!s)throw std::invalid_argument("shape");
    return true;
}
// For direction d with range 1, solve min f(w)-t*d'w on the simplex.
// The linearisation gap supplies a dual inequality even for a nonexact solve.
Side support(const Data& z,const D& initial,const D& direction,
             double budget_in,double budget_out){
    const double shift=direction.minCoeff();
    const double span=direction.maxCoeff()-shift;
    Side side{initial.dot(direction),direction.maxCoeff(),initial};
    if(span==0){side.inside=side.outside;return side;}
    D d=(direction.array()-shift)/span;
    auto S=all(d.size());
    Eigen::Index imax;d.maxCoeff(&imax);
    D vertex=D::Unit(d.size(),imax);
    if(z.loss(vertex)<=budget_in){side.inside=side.outside;side.witness=vertex;return side;}
    double left=0,right=INFINITY;
    double trial=std::max(1.e-12,std::sqrt(budget_out*std::max(1.e-20,z.H.diagonal().maxCoeff())));
    for(int k=0;k<100;k++){
        auto sub=solve(z,z.H,z.b+.5*trial*d,S);
        ++side.calls;
        if(sub.status!="ok"){side.failed=true;break;}
        D v=vec(sub.w);
        double bound=shift+span*(d.dot(v)+(budget_out-sub.mse+sub.gap)/trial);
        if(!std::isfinite(bound)){side.failed=true;break;}
        side.outside=std::min(side.outside,bound);
        if(sub.mse>budget_in){
            right=trial;
            D h=v-initial;
            double lin=2*h.dot(z.H*initial-z.b),quad=h.dot(z.H*h),origin=z.loss(initial);
            double a=0,b=1;
            for(int it=0;it<55;++it){
                double t=.5*(a+b);
                if(origin+t*(lin+t*quad)<=budget_in)a=t;else b=t;
            }
            v=(initial+a*h).cwiseMax(0.);
            v/=v.sum();
            if(z.loss(v)>budget_in)v=(1.-1e-10)*v+1e-10*initial;
        }else left=trial;
        if(z.loss(v)<=budget_in&&v.dot(direction)>side.inside){
            side.inside=v.dot(direction);side.witness=v;
        }
        if(side.outside-side.inside<1e-11)break;
        double next=std::isfinite(right)?(left+right)/2:2*trial;
        if(next==trial)break;
        trial=next;
    }
    return side;
}
void report(const Input&e,double fraction,std::ostream& out,std::ostream* witnesses){
    const auto t=std::chrono::steady_clock::now();
    auto reject=[&](const std::string& why){
        out<<e.id<<','<<fraction<<','<<why;
        for(int i=0;i<19;i++)out<<",NA";
        out<<'\n';
    };
    Clock prev=0;
    for(auto&r:e.rows){
        if(r.end<=prev||r.visible<r.end||r.visible>e.release||!valid(r.x)||!std::isfinite(r.y))
            return reject("invalid_rows");
        prev=r.end;
    }
    if(!(e.anchor>0&&e.dividend>=0&&e.split>0&&e.lo>0&&e.lo<=e.in_lo&&
         e.in_lo<=e.point+1.e-12&&e.point<=e.in_hi+1.e-12&&e.in_hi<=e.hi&&
         valid(e.a)&&valid(e.w)))return reject("invalid_input");
    Data z(e.rows);
    D w=vec(e.w),a=vec(e.a);
    if(w.minCoeff()<0||std::abs(w.sum()-1)>1.e-10||
       std::abs(e.value(w.dot(a))-e.point)>1.e-11*std::max(1.,e.point))return reject("point_mismatch");
    double f=z.loss(w),eps=fraction==0?0.:std::max(1.e-8,fraction*f);
    D g=2*(z.H*w-z.b);
    double lower=std::max(0.,f-std::max(0.,w.dot(g)-g.minCoeff()));
    if(f>lower+eps)return reject("gap_exceeds_budget");
    auto up=support(z,w,a,lower+eps,f+eps);
    auto down=support(z,w,-a,lower+eps,f+eps);
    double lo_out=e.value(-down.outside),lo_in=e.value(-down.inside);
    double hi_in=e.value(up.inside),hi_out=e.value(up.outside);
    if(!(lo_out>0&&hi_in>0&&std::isfinite(hi_out)))return reject("nonpositive");
    double gap=std::max(lo_in-lo_out,hi_out-hi_in);
    bool primary=fraction==.05;
    // An outer endpoint must at least contain all reference witnesses.
    double violation=primary?std::max({0.,e.lo-lo_in,hi_in-e.hi,lo_out-e.in_lo,e.in_hi-hi_out}):NA;
    double tol=1.e-10*std::max(1.,e.point);
    auto status=up.failed||down.failed?"subproblem_failed":
        (lo_in<lo_out-tol||hi_in>hi_out+tol||violation>tol)?"inconsistent":
        gap>tol?"bracket":"resolved";
    double usec=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count();
    out<<e.id<<','<<fraction<<','<<status<<','<<e.n<<','<<e.p<<','<<f<<','<<(f-lower)<<','<<eps<<','
       <<lo_out<<','<<lo_in<<','<<hi_in<<','<<hi_out<<','<<gap<<','<<violation<<','
       <<(primary?1.e4*std::log(lo_out/e.lo):NA)<<','<<(primary?1.e4*std::log(lo_in/e.lo):NA)<<','
       <<(primary?1.e4*std::log(e.hi/hi_out):NA)<<','<<(primary?1.e4*std::log(e.hi/hi_in):NA)<<','
       <<z.loss(down.witness)<<','<<z.loss(up.witness)<<','<<(down.calls+up.calls)<<','<<usec<<'\n';
    if(witnesses)for(auto& pair:{std::pair<const char*,const Side*>{"low",&down},{"high",&up}}){
        *witnesses<<e.id<<' '<<fraction<<' '<<pair.first;
        for(auto x:pair.second->witness)*witnesses<<' '<<x;
        *witnesses<<'\n';
    }
}
}
int main(int argc,char**argv)try{
    bool curve=false;
    std::ofstream witnesses;
    for(int i=1;i<argc;++i){
        if(std::string(argv[i])=="--curve")curve=true;
        else if(std::string(argv[i])=="--witness"&&i+1<argc){
            witnesses.open(argv[++i]);
            if(!witnesses)throw std::runtime_error("witness output");
            witnesses<<std::setprecision(17);
        }else throw std::invalid_argument("option");
    }
    std::cout<<std::setprecision(17)
      <<"id,fraction,status,n,p,f0,cls_gap,eps,min_outer,min_inner,max_inner,max_outer,max_gap,violation,"
        "down_slack_min_bp,down_slack_max_bp,up_slack_min_bp,up_slack_max_bp,loss_low,loss_high,calls,us\n";
    std::set<std::string> ids;
    Input e;
    while(read(std::cin,e)){
        if(!ids.insert(e.id).second)throw std::invalid_argument("duplicate id");
        for(double h:{0.,.01,.05,.10,.25})if(curve||h==.05)
            report(e,h,std::cout,witnesses.is_open()?&witnesses:nullptr);
    }
    return ids.empty()||!std::cout||(!std::cin.eof())||(witnesses.is_open()&&!witnesses);
}catch(std::exception& e){std::cerr<<e.what()<<'\n';return 2;}
