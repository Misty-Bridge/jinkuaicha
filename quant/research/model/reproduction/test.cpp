#include "model.hpp"
#include <iostream>
#include <cmath>
#include <chrono>
#include <random>
#include <iomanip>
#include <stdexcept>
using namespace ml08;
#define check(ok) if(!(ok))throw std::logic_error(#ok)
int main(){
 std::cout<<std::unitbuf<<std::setprecision(15);
 for(double c:{.01,.0005,0.}){
  std::vector<Row> rows;
  for(int i=1;i<=252;i++)rows.push_back({i,i,0,{c/2,-c/2}});
  auto w=train("synthetic",rows,300,307);
  auto z=flip(rows,w.cls,{.02,-.01},.006);
  std::cout<<w.cls.status<<" "<<w.cls.gap<<" "<<z.status<<" "<<z.upper<<" "<<c*c/900<<"\n";check(w.cls.status=="ok"&&std::abs(z.upper-c*c/900)<2e-15);
  auto p=predict(w,300,{.02,-.01},1);
  std::cout<<"flip "<<c<<" "<<z.lower<<" "<<z.upper<<" "<<p.inner_lo<<" "<<p.inner_hi<<"\n";
  check(p.status=="approx"&&p.lo<=p.inner_lo&&p.hi>=p.inner_hi);
  check(flip(rows,w.cls,{.005,.005},.006).status=="unreachable");
  check(predict(w,307,{.02,-.01},1).status=="anchor");
  check(predict(w,301,{.02,-.01},0).status=="unavailable");
  auto first=w.version;rows.back().visible=400;
  auto prev=train("synthetic",rows,300,307);
  rows.back().y=123;check(prev.n==251&&prev.version==train("synthetic",rows,300,307).version&&first!=prev.version);
 }
 std::mt19937 rng(20261230);std::normal_distribution<double> N(0,.01);
 std::vector<Row> rows;
 for(int i=1;i<=252;i++){
  V x(100);double common=N(rng);
  for(auto&v:x)v=common+.3*N(rng);
  double y=.6*x[0]+.4*x[1]+.05*N(rng);rows.push_back({i,i,y,x});
 }
 auto start=std::chrono::steady_clock::now();auto ms=[&](){return std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();};
 for(int k:{8,16,32,64}){
  Config cfg;cfg.pairs=k;auto t=ms();
  auto w=train("sim",rows,300,307,nullptr,cfg);double tr=ms()-t;
  check(w.cls.status=="ok"&&w.stable.status=="ok");
  std::vector<Week> batch(200,w);t=ms();double sum=0;
  for(auto&b:batch){auto p=predict(b,301,rows[0].x,1);check(p.status=="approx");sum+=p.hi;}
  std::cout<<"pairs "<<k<<" train_ms "<<tr<<" predict200_ms "<<ms()-t<<" checksum "<<sum<<"\n";
 }
}
