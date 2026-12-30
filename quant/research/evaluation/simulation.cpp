#include "model.hpp"
#include <cmath>
#include <iostream>
#include <random>
#include <numeric>
using namespace ml08;
using namespace std;
double dot(const V& a,const V& b){return inner_product(a.begin(),a.end(),b.begin(),0.);}
int main(){
 cout<<"n,p,rho,noise,delay,missing,regime,rep,model,individual,group,loss\n";
 for(int n:{150,252})for(int p:{8,24})for(int rep=0;rep<12;rep++)
 for(string regime:{"stable","diverge","jump","drift"}){
  mt19937 rng(20261230+rep*10000+p*100+n);normal_distribution<double> z;
  double rho=rep%2?.99:.8,sigma=rep%3?.001:.003;
  int delay=rep%4<2?1:5;bool missing=rep%3==1;
  auto generate=[&](double r){
   V x(p);double common=0;
   for(int j=0;j<p;++j){if(j%2==0)common=z(rng);x[j]=.01*(sqrt(r)*common+sqrt(1-r)*z(rng));}
   return x;
  };
  auto truth=[&](int t){
   V v(p);double m=regime=="jump"&&t>=n-15?.7:regime=="drift"?.6*t/n:0;
   v[0]=.7-m;v[2]=.3;v[4]=m;return v;
  };
  vector<Row> h;Week w;Controls ctl;
  for(int i=0;i<n;i++){
   V x=generate(rho);double y=dot(x,truth(i))+sigma*z(rng);
   h.push_back({100+i,100+i+delay,missing&&i%13==0?NA:y,x});
   if(i==n-6||i==n-1)w=train_controls(ctl,"sim",h,100+i,105+i,&w);
  }
  vector<V> test;
  for(int i=0;i<100;i++)test.push_back(generate(regime=="diverge"?.1:rho));
  V target=truth(n);
  for(auto [name,f]:initializer_list<pair<string,Fit>>{{"cls",w.cls},{"stable",w.stable},{"off",ctl.no_time},{"unit",ctl.individual}}){
   cout<<n<<','<<p<<','<<rho<<','<<sigma<<','<<delay<<','<<missing<<','<<regime<<','<<rep<<','<<name<<',';
   if(int(f.w.size())!=p){cout<<"NA,NA,NA\n";continue;}
   double indiv=0,group=0,loss=0;
   for(int i=0;i<p;i++){
    indiv+=abs(f.w[i]-target[i]);
    if(i%2)group+=abs(f.w[i]+f.w[i-1]-target[i]-target[i-1]);
   }
   for(auto& x:test)loss+=abs(log1p(dot(x,f.w))-log1p(dot(x,target)))*10000;
   cout<<indiv/2<<','<<group/2<<','<<loss/test.size()<<'\n';
  }
 }
}
