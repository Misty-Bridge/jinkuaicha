#include "model.hpp"
#include <Eigen/Dense>
#include <openssl/sha.h>
#include <random>
#include <numeric>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <stdexcept>
namespace ml08 {
namespace {
using M=Eigen::MatrixXd;
using D=Eigen::VectorXd;
using I=std::vector<int>;
D vec(const V& v){return Eigen::Map<const D>(v.data(),v.size());}
V out(const D& v){return V(v.data(),v.data()+v.size());}
I all(int p){I a(p);std::iota(a.begin(),a.end(),0);return a;}
struct Data{
 M X,H;D y,b;double scale;
 Data(const std::vector<Row>& r):X(r.size(),r.front().x.size()),y(r.size()){
  for(int i=0;i<X.rows();i++){X.row(i)=vec(r[i].x);y[i]=r[i].y;}
  H=X.transpose()*X/X.rows(); b=X.transpose()*y/X.rows();scale=std::max(1e-8,y.squaredNorm()/X.rows());
 }
 double loss(const D&w)const{return (X*w-y).squaredNorm()/X.rows();}
};
Fit measure(const Data&t,const D&w,double gap=0,int n=0){
 double mse=t.loss(w),v=(t.y.array()-t.y.mean()).square().mean();
 if(!w.allFinite()||w.minCoeff()<0||std::abs(w.sum()-1)>1e-10||!std::isfinite(mse+gap))return {"invalid"};
 return {"ok",out(w),mse,v>0?1-mse/v:NA,gap,n};
}
// Active faces, with a small numerical diagonal only for the face solve.
// Optimality is checked against the original objective over the permitted face.
Fit solve(const Data&t,const M&H,const D&b,const I&S){
 if(S.empty())return {"empty_support"};
 int p=b.size();D w=D::Zero(p);I a={S[0]};w[S[0]]=1;
 double h=std::max(1e-12,H.diagonal().maxCoeff());
 for(int it=1;it<10*p+50;++it){
  M K=H(a,a);K.diagonal().array()+=h*1e-13;
  int last=int(a.size())-1;
  D z=D::Ones(a.size());
  if(last){
   M A=K.topLeftCorner(last,last);
   D rhs(last);
   for(int i=0;i<last;i++){
    rhs[i]=b[a[i]]-b[a[last]]-K(i,last)+K(last,last);
    for(int j=0;j<last;j++)A(i,j)+=K(last,last)-K(last,j)-K(i,last);
   }
   auto ld=A.ldlt();if(ld.info()!=Eigen::Success)return {"singular"};
   z.head(last)=ld.solve(rhs);
   z[last]=1-z.head(last).sum();
  }
  if(!z.allFinite())return {"nonfinite"};
  int drop=-1;double step=1;
  for(int i=0;i<z.size();i++)if(z[i]<-1e-13){
   double s=w[a[i]]/(w[a[i]]-z[i]);if(s<=step){step=s;drop=i;}
  }
  D v=D::Zero(p);v(a)=z;
  w=((1-step)*w+step*v).cwiseMax(0);
  if(drop>=0){w[a[drop]]=0;a.erase(a.begin()+drop);}
  if(!(w.sum()>0))return {"invalid_face"};
  w/=w.sum();
  if(drop>=0)continue;
  D g=2*(H*w-b);int k=S[0];for(int j:S)if(g[j]<g[k])k=j;
  double gap=std::max(0.,g.dot(w)-g[k]);
  if(gap<=1e-11*h+1e-15)return measure(t,w,gap,it);
  if(std::find(a.begin(),a.end(),k)!=a.end())break;
  a.push_back(k);
 }
 return {"not_converged"};
}
I groups(const Data&t,bool use){
 int p=t.b.size();I a=all(p);if(!use)return a;
 M Z=t.X.rowwise()-t.X.colwise().mean();
 for(int j=0;j<p;j++){double n=Z.col(j).norm();if(n>1e-14)Z.col(j)/=n;else Z.col(j).setZero();}
 M R=Z.transpose()*Z;
 for(int i=0;i<p;i++)for(int j=0;j<i;j++)if(R(i,j)>=.9&&a[i]!=a[j]){
  int from=a[i],to=a[j];std::replace(a.begin(),a.end(),from,to);
 }
 return a;
}
struct Support{I cols;std::string status;};
Support select(const Data&t,double alpha){
 int p=t.b.size();D d=t.H.diagonal().cwiseMax(1e-30).cwiseSqrt().cwiseInverse();
 M H=d.asDiagonal()*t.H*d.asDiagonal();D b=t.b.cwiseProduct(d);
 double l=alpha*std::max(0.,b.maxCoeff());
 D w=D::Zero(p),r=b.array()-l;
 for(int it=0;it<4000;it++){
  for(int j=0;j<p;j++)if(H(j,j)>.5){
   double delta=std::max(-w[j],r[j]/H(j,j));
   if(delta){w[j]+=delta;r.noalias()-=delta*H.col(j);}
  }
  double kkt=0;
  for(int j=0;j<p;j++)kkt=std::max(kkt,w[j]>1e-12?std::abs(r[j]):std::max(0.,r[j]));
  if(kkt<=1e-7*std::sqrt(t.scale)){
   I s;for(int j=0;j<p;j++)if(w[j]>1e-10)s.push_back(j);
   return {s,s.empty()?"empty_support":"ok"};
  }
 }
 return {{},"lasso_not_converged"};
}
Fit stable(const Data&t,I s,const I&g,const V&prev,double l,double eta,bool carry=true){
 int p=t.b.size();M H=t.H/t.scale;D b=t.b/t.scale;H.diagonal().array()+=eta;
 if(!prev.empty()){
  for(int i=0;i<p;i++){
   if(carry&&prev[i]>1e-10&&std::find(s.begin(),s.end(),i)==s.end())s.push_back(i);
   for(int j=0;j<p;j++)if(g[i]==g[j]){H(i,j)+=l;b[i]+=l*prev[j];}
  }
 }
 return solve(t,H,b,s);
}
struct Fold {Data train,prev,test;I g;};
I support(const Fit&f){I s;for(int j=0;j<int(f.w.size());++j)if(f.w[j]>1e-10)s.push_back(j);return s;}
void cv(Week&r,const std::vector<Row>&rows,const Data&t,const V&prior,Config cfg){
 std::vector<Fold> fs;
 for(int offset:{42,21}){
  int cut=rows.size()-offset;
  auto prefix=[&](int k){
   std::vector<Row> a;
   for(int j=0;j<k;j++)if(rows[j].visible<=rows[k-1].end)a.push_back(rows[j]);
   return a;
  };
  auto f=prefix(cut),p=prefix(cut-5);
  if(f.size()<63||p.size()<58){r.stable.status=r.lasso.status="short_cv";return;}
  Data tr(f);
  fs.push_back({tr,Data(p),Data(std::vector<Row>(rows.begin()+cut,rows.begin()+cut+21)),groups(tr,cfg.group)});
 }
 double best=INFINITY;int count=INT_MAX;
 for(double alpha:{1.,.3,.1,.03,.01,.003}){
  double score=0;int k=0;
  for(auto&f:fs){
   auto a=select(f.train,alpha);auto fit=solve(f.train,f.train.H,f.train.b,a.cols);
   if(fit.w.empty()){score=INFINITY;break;}
   score+=f.test.loss(vec(fit.w));k+=a.cols.size();
  }
  if(score<best-1e-16||(std::abs(score-best)<=1e-16&&k<count)){best=score;r.alpha=alpha;count=k;}
 }
 auto sel=std::isfinite(r.alpha)?select(t,r.alpha):Support{{},"cv_failed"};
 r.lasso=sel.cols.empty()?Fit{sel.status}:solve(t,t.H,t.b,sel.cols);
 if(cfg.sparse&&sel.cols.empty()){r.stable.status=sel.status;return;}
 I s=cfg.sparse?sel.cols:all(t.b.size());r.lambda=0;
 if(cfg.temporal&&!prior.empty()){
  V scores(5);V grid={0,.001,.01,.1,1};
  for(auto&f:fs){
   auto a=cfg.sparse?select(f.train,r.alpha).cols:all(t.b.size());
   auto p=cfg.sparse?select(f.prev,r.alpha).cols:all(t.b.size());
   Fit start=stable(f.prev,p,groups(f.prev,cfg.group),{},0,cfg.eta);
   if(start.w.empty()||a.empty()){r.stable.status="cv_support";return;}
   for(int i=0;i<5;i++){
    Fit fit=stable(f.train,a,f.g,start.w,grid[i],cfg.eta);
    scores[i]+=fit.w.empty()?INFINITY:f.test.loss(vec(fit.w));
   }
  }
  auto it=std::min_element(scores.begin(),scores.end());
  if(!std::isfinite(*it)){r.stable.status="cv_failed";return;}
  r.lambda=grid[it-scores.begin()];
 }
 r.stable=stable(t,s,r.groups,cfg.temporal?prior:V{},r.lambda,cfg.eta);
}
bool valid(const V&v){return !v.empty()&&std::all_of(v.begin(),v.end(),[](double x){return std::isfinite(x)&&std::abs(x)<1e5;});}
std::string hash(const std::string&s){
 unsigned char md[32]; SHA256(reinterpret_cast<const unsigned char*>(s.data()),s.size(),md);
 std::ostringstream o;o<<std::hex;for(unsigned char x:md)o<<std::setfill('0')<<std::setw(2)<<int(x);
 return o.str();
}
void bounds(Week&r,const Data&t,int pairs){
 auto &f=r.cls;D w=vec(f.w);int p=w.size();
 r.epsilon=std::max(1e-8,.05*f.mse);r.lower=std::max(0.,f.mse-f.gap);
 if(f.mse>r.lower+r.epsilon)return;
 r.inner.push_back(f.w);
 if(p==1||pairs==0)return;
 M P=M::Identity(p,p)-M::Constant(p,p,1./p);
 Eigen::SelfAdjointEigenSolver<M> eig(P*t.H*P);
 if(eig.info()!=Eigen::Success)return;
 I order=all(t.X.rows());
 std::stable_sort(order.begin(),order.end(),[&](int i,int j){return t.X.row(i).squaredNorm()>t.X.row(j).squaredNorm();});
 for(int j=0;j<pairs;j++){
  D d(p);
  if(j%2)d=P*eig.eigenvectors().col((j/2+1)%p);
  else d=P*t.X.row(order[(j/2)%order.size()]).transpose();
  if(d.norm()<1e-14)d=P.col(j%p);
  d.normalize();
  for(double sign:{-1.,1.}){
   double tilt=std::sqrt(r.epsilon*std::max(1e-12,d.dot(t.H*d)));
   Fit z=solve(t,t.H,t.b+sign*tilt*d,all(p));if(z.w.empty())continue;
   D h=vec(z.w)-w;double lin=2*h.dot(t.H*w-t.b),quad=h.dot(t.H*h);
   double L=0,R=1;
   for(int k=0;k<38;k++){
    double m=(L+R)*.5;
    if(f.mse+m*lin+m*m*quad<=r.lower+r.epsilon)L=m;else R=m;
   }
   D v=(w+L*h).cwiseMax(0);v/=v.sum();
   if(t.loss(v)<=r.lower+r.epsilon)r.inner.push_back(out(v));
   D g=2*(t.H*v-t.b);
   double b=f.mse+r.epsilon-t.loss(v)+g.dot(v);
   r.outer.push_back(out((g.array()-b).matrix()/(2*tilt)));
  }
 }
}
}
static Week run(Controls* controls,const std::string& series,const std::vector<Row>&history,Clock release,Clock until,const Week*prior,Config cfg){
 Week r;r.series=series;r.release=release;r.until=until;
 if(series.empty()||release<=0||until<=release||cfg.window<126||cfg.window>504||cfg.pairs<0||cfg.pairs>128||!(cfg.eta>0&&cfg.eta<=1))throw std::invalid_argument("config");
 std::vector<Row> rows;Clock last=0;
 for(auto&x:history){
  if(x.end>release)continue;
  if(x.end<=last)throw std::invalid_argument("order");
  last=x.end;rows.push_back(x);
 }
 if(rows.size()>size_t(cfg.window))rows.erase(rows.begin(),rows.end()-cfg.window);
 std::erase_if(rows,[&](const Row&x){return x.visible<x.end||x.visible>release||!std::isfinite(x.y)||std::abs(x.y)>1e4||!valid(x.x);});
 r.n=rows.size();
 if(r.n<126){r.cls.status=r.stable.status="short";return r;}
 int p=rows[0].x.size();if(p>512)throw std::invalid_argument("dimension");
 V prev;
 if(prior&&prior->release>0&&prior->release<release&&prior->series==series&&prior->until==release&&prior->stable.status=="ok"&&int(prior->stable.w.size())==p&&valid(prior->stable.w)){
  D v=vec(prior->stable.w);if(v.minCoeff()>=0&&std::abs(v.sum()-1)<1e-10)prev=prior->stable.w;
 }
 std::ostringstream os;os<<std::setprecision(17)<<"ml08-v2 "<<series<<' '<<release<<' '<<until<<' '<<cfg.window<<' '<<cfg.pairs<<' '<<cfg.group<<cfg.temporal<<cfg.sparse<<' '<<cfg.eta;
 for(auto v:prev)os<<' '<<v;
 for(auto&x:rows){
  if(int(x.x.size())!=p)throw std::invalid_argument("columns");
  os<<'|'<<x.end<<' '<<x.visible<<' '<<x.y;for(double z:x.x)os<<' '<<z;
 }

 Data t(rows);auto S=all(p);r.groups=groups(t,cfg.group);
 r.cls=solve(t,t.H,t.b,S);r.equal=measure(t,D::Constant(p,1./p));
 D score=t.H.diagonal()-2*t.b;Eigen::Index best;score.minCoeff(&best);
 r.single=measure(t,D::Unit(p,best));
 D q(r.n);for(int i=0;i<r.n;i++)q[i]=std::exp2((i+1-r.n)/63.);q/=q.sum();
 r.ewls=solve(t,t.X.transpose()*q.asDiagonal()*t.X,t.X.transpose()*q.asDiagonal()*t.y,S);
 r.ridge=stable(t,S,r.groups,{},0,cfg.eta);
 r.shrink=stable(t,S,all(p),prev,.01,cfg.eta);
 cv(r,rows,t,prev,cfg);
 if(controls&&r.stable.status=="ok"){
   I s=cfg.sparse?select(t,r.alpha).cols:S;
   controls->fresh=s.size();
   V v=cfg.temporal?prev:V{};
   controls->full=stable(t,S,r.groups,v,r.lambda,cfg.eta);
   controls->fresh_only=stable(t,s,r.groups,v,r.lambda,cfg.eta,false);
   controls->no_time=stable(t,s,r.groups,v,0,cfg.eta);
   controls->individual=stable(t,s,S,v,r.lambda,cfg.eta);
   for(int j=0;j<int(v.size());++j)
    if(v[j]>1e-10&&std::find(s.begin(),s.end(),j)==s.end())s.push_back(j);
   controls->active=s;
 }
 if(!r.cls.w.empty())bounds(r,t,cfg.pairs);
#ifndef ML08_SOURCE
#define ML08_SOURCE "manual-unpinned"
#endif
 os<<"|v2-reduced|"<<ML08_SOURCE<<"|"<<r.alpha<<" "<<r.lambda;
 for(auto g:r.groups)os<<" "<<g;
 for(auto f:{&r.cls,&r.stable,&r.lasso,&r.single,&r.equal,&r.ewls,&r.shrink,&r.ridge}){
  os<<"|"<<f->status<<" "<<f->gap<<" "<<f->iterations;
  for(auto x:f->w)os<<" "<<x;
 }
 for(auto pool:{&r.inner,&r.outer})for(auto&row:*pool){
  os<<"|";for(double x:row)os<<" "<<x;
 }
 r.version=hash(os.str());
 return r;
}
Prediction predict(const Week&r,Clock asof,const V&a,double B,double d,double s){
 Prediction z{"unavailable"};
 if(!std::isfinite(B+d+s)||B<=0||s<=0||d<0)return z;
 z.status="anchor";
 if(asof<r.release||asof>=r.until||r.version.empty()||a.size()!=r.cls.w.size()||!valid(a))return z;
 auto value=[&](double v){return (B*(1+v)-d)/s;};
 auto dot=[&](const V&w){return w.size()==a.size()?std::inner_product(w.begin(),w.end(),a.begin(),0.):NA;};
 z.cls=value(dot(r.cls.w));z.stable=value(dot(r.stable.w));
 if(!(z.stable>0&&std::isfinite(z.stable)))z.stable=NA;
 if(!(z.cls>0&&std::isfinite(z.cls)))return {"anchor"};
 z.status="point";
 if(r.inner.empty())return z;
 double hi=*std::max_element(a.begin(),a.end()),lo=*std::min_element(a.begin(),a.end());
 double l=INFINITY,h=-INFINITY;
 for(auto&w:r.inner){double y=dot(w);if(!std::isfinite(y))return {"anchor"};l=std::min(l,y);h=std::max(h,y);}
 for(auto&v:r.outer){
  if(v.size()!=a.size())return {"anchor"};
  double u=-INFINITY,b=INFINITY;
  for(size_t j=0;j<a.size();j++){if(!std::isfinite(v[j]))return {"anchor"};u=std::max(u,a[j]-v[j]);b=std::min(b,a[j]+v[j]);}
  hi=std::min(hi,u);lo=std::max(lo,b);
 }
 lo-=1e-12;hi+=1e-12;
 if(lo>l||hi<h||value(lo)<=0||!std::isfinite(value(hi)))return {"anchor"};
 z.status="approx";z.lo=value(lo);z.hi=value(hi);z.inner_lo=value(l);z.inner_hi=value(h);return z;
}
Flip flip(const std::vector<Row>&rows,const Fit&f,const V&a,double parity){
 if(rows.empty()||!valid(a)||f.w.size()!=a.size()||!valid(f.w)||!std::isfinite(parity))return {"invalid"};
 for(auto&r:rows)if(r.x.size()!=a.size()||!valid(r.x)||!std::isfinite(r.y))return {"invalid"};
 Data t(rows);D w=vec(f.w),v=vec(a);I S=all(v.size());
 if(w.minCoeff()<0||std::abs(w.sum()-1)>1e-10)return {"invalid"};
 double m=parity-w.dot(v),base=t.loss(w);D g=2*(t.H*w-t.b);
 double L=std::max(0.,base-std::max(0.,g.dot(w)-g.minCoeff()));
 if(std::abs(m)<=1e-15)return {"parity",0,0,f.w};
 if(m<0){v=-v;parity=-parity;}
 double top=v.maxCoeff();if(top<parity)return {"unreachable",INFINITY,INFINITY};
 if(top==parity){
  std::erase_if(S,[&](int i){return v[i]!=top;});auto z=solve(t,t.H,t.b,S);
  if(z.w.empty())return {"failed"};
  return {"touch",std::max(0.,z.mse-z.gap-base),z.mse-L,z.w};
 }
 double lo=0,hi=1e-9,lb=0;
 Eigen::Index j;v.maxCoeff(&j);D witness=D::Unit(v.size(),j);
 double ub=t.loss(witness)-L;
 for(int i=0;i<100;i++){
  auto z=solve(t,t.H,t.b+.5*hi*v,S);if(z.w.empty())break;
  D q=vec(z.w);double miss=parity-v.dot(q);
  lb=std::max(lb,z.mse+hi*miss-z.gap-base);
  if(miss>0)q+=(miss/(top-v.dot(q)))*(D::Unit(v.size(),j)-q);
  if(v.dot(q)<parity)q=.999999999999*q+1e-12*D::Unit(v.size(),j);
  if(v.dot(q)>=parity&&t.loss(q)-L<ub){witness=q;ub=t.loss(q)-L;}
  if(ub-lb<1e-15||miss<=0)break;
  lo=hi;hi*=2;
 }
 for(int i=0;i<65&&ub-lb>1e-15;i++){
  double mu=(lo+hi)/2;auto z=solve(t,t.H,t.b+.5*mu*v,S);if(z.w.empty())break;
  D q=vec(z.w);double miss=parity-v.dot(q);
  lb=std::max(lb,z.mse+mu*miss-z.gap-base);
  if(miss>0)lo=mu;
  else {hi=mu;if(z.mse-L<ub){ub=z.mse-L;witness=q;}}
 }
 if(lb>ub+1e-14||!std::isfinite(lb+ub))return {"failed"};
 return {ub-lb<1e-12?"resolved":"bracket",std::max(0.,lb-1e-14),std::max(0.,ub),out(witness)};
}
}


namespace ml08 {
Week train(const std::string&s,const std::vector<Row>&x,Clock r,Clock u,const Week*p,Config c){return run(nullptr,s,x,r,u,p,c);}
Week train_controls(Controls&d,const std::string&s,const std::vector<Row>&x,Clock r,Clock u,const Week*p,Config c){d={};return run(&d,s,x,r,u,p,c);}
V batch_returns(const std::vector<Fit>&fits,const V&a){
 V z(fits.size(),NA);if(!valid(a))return z;
 M W=M::Zero(fits.size(),a.size());
 for(size_t i=0;i<fits.size();i++){
  auto&f=fits[i];if(f.status!="ok"||f.w.size()!=a.size()||!valid(f.w))continue;
  W.row(i)=vec(f.w);z[i]=0;
 }
 D y=W*vec(a);for(size_t i=0;i<z.size();i++)if(z[i]==0)z[i]=y[i];
 return z;
}
Band residual_band(const std::vector<std::pair<Clock,double>>& errors,Clock asof,double e){
 if(!(e>0&&std::isfinite(e)))return {};
 V a,b;Clock last=0;
 for(auto [time,x]:errors){
  if(time>asof)continue;
  if(time<=0||time<last||!std::isfinite(x))return {};
  last=time;a.push_back(x);b.push_back(std::abs(x));
 }
 if(a.size()<60)return {};
 for(auto v:{&a,&b}){
  if(v->size()>126)v->erase(v->begin(),v->end()-126);
  std::sort(v->begin(),v->end());
 }
 return {e*std::exp(a[(a.size()*5+99)/100-1]),e*std::exp(a[(a.size()*95+99)/100-1]),1e4*b[(b.size()*90+99)/100-1]};
}
}
