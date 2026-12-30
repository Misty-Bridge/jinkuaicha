#include "model.hpp"
#include <iostream>
#include <iomanip>
#include <fstream>
#include <sstream>
using namespace ml08;
int main(int argc,char**argv)try{
 if(argc<5||argc>6)return 2;
 int p=std::stoi(argv[4]);if(p<1||p>512)return 2;
 std::vector<Row> rows;std::string line;
 while(std::getline(std::cin,line)){
  std::istringstream s(line);Row row{};std::string token;
  if(!(s>>row.end>>row.visible))return 2;
  auto num=[&](){if(!(s>>token))throw std::invalid_argument("missing");size_t n=0;double x=std::stod(token,&n);if(n!=token.size())throw std::invalid_argument("number");return x;};
  row.y=num();for(int j=0;j<p;j++)row.x.push_back(num());
  if(s>>token)return 2;
  rows.push_back(row);
 }
 Week prior;
 if(argc==6){
  std::ifstream f(argv[5]);std::string name;
  while(f>>name){
   std::getline(f,line);std::istringstream s(line);
   if(name=="week")s>>prior.series>>prior.release>>prior.until>>prior.version;
   if(name=="stable"){
    std::string dummy;s>>prior.stable.status;
    for(int i=0;i<4;i++)s>>dummy;
    double x;while(s>>x)prior.stable.w.push_back(x);
   }
  }
  if(prior.series!=argv[1]||prior.until!=std::stoll(argv[2])||prior.version.size()!=64||prior.stable.status!="ok"||int(prior.stable.w.size())!=p)return 2;
 }
 Controls d;Week w=train_controls(d,argv[1],rows,std::stoll(argv[2]),std::stoll(argv[3]),argc==6?&prior:nullptr);
 std::cout<<std::setprecision(17)<<"week "<<w.series<<" "<<w.release<<" "<<w.until<<" "<<w.version<<" "<<w.n<<" "<<w.alpha<<" "<<w.lambda<<" "<<w.epsilon<<" "<<w.lower<<"\n";
 auto dump=[](const auto&v){for(auto x:v)std::cout<<" "<<x;std::cout<<"\n";};
 auto fit=[&](auto name,const Fit&f){std::cout<<name<<" "<<f.status<<" "<<f.mse<<" "<<f.r2<<" "<<f.gap<<" "<<f.iterations;dump(f.w);};
 fit("cls",w.cls);fit("stable",w.stable);fit("lasso",w.lasso);fit("single",w.single);fit("equal",w.equal);fit("ewls",w.ewls);fit("ridge",w.ridge);fit("shrink",w.shrink);
 fit("no_time",d.no_time);fit("individual",d.individual);fit("full",d.full);fit("fresh_only",d.fresh_only);std::cout<<"support "<<d.fresh;dump(d.active);
 std::cout<<"groups";dump(w.groups);
 for(auto&v:w.inner){std::cout<<"inner";dump(v);}
 for(auto&v:w.outer){std::cout<<"outer";dump(v);}
 return w.cls.status=="ok"?0:3;
}catch(...){return 2;}
