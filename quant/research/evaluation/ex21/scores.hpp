#pragma once
#include "common.hpp"

namespace ext {
inline double scale(double q){
    need(isfinite(q)&&q>=0,"invalid q");
    return max(q,1.);
}
inline size_t monotone(Prob& p){
    size_t changed=0;
    for(size_t j=0;j<p.size();++j){
        need(p[j]>=0&&p[j]<=1,"tail probability domain");
        if(j%18!=0&&p[j]>p[j-1]){
            need(p[j]-p[j-1]<1.e-12,"nonmonotonic tail");
            p[j]=p[j-1];++changed;
        }
    }
    return changed;
}
inline Prob read_prob(const Fields& fields,size_t offset,size_t& repaired){
    Prob p;
    need(fields.size()==p.size()+offset,"probability vector size");
    for(size_t i=0;i<p.size();++i)p[i]=number(fields[i+offset]);
    repaired+=monotone(p);return p;
}
inline Prob read_global(const fs::path& path,size_t& repaired){
    ifstream input(path);string s;
    need(bool(getline(input,s)),"missing forest prior");
    auto p=read_prob(split(s),0,repaired);
    need(!getline(input,s)&&input.eof()&&!input.bad(),"forest prior length");
    return p;
}
inline double interpolate(const Prob& p,int sign,double z){
    need((sign==1||sign==-1)&&isfinite(z)&&z>=0,"interpolation domain");
    int off=sign<0?18:0;
    if(z>=grid.back())return p[off+17];
    auto it=lower_bound(grid.begin(),grid.end(),z);
    int j=int(it-grid.begin());
    if(*it==z)return p[off+j];
    double w=(z-grid[j-1])/(grid[j]-grid[j-1]);
    return p[off+j-1]+w*(p[off+j]-p[off+j-1]);
}
inline double tail(span<const Err> v,int s,double m){
    need((s==1||s==-1)&&isfinite(m)&&m>=0&&v.size()>=60&&v.size()<=126,"tail history");
    int hits=count_if(v.begin(),v.end(),[=](auto& e){return s*e.e>=m;});
    return (1.+hits)/(v.size()+2.);
}
// For the Brier comparison, use the contemporaneous q on the entire history.
// This is intentionally not the smoothed T evaluated at a transaction price.
inline Prob empirical(span<const Err> v,double Q){
    need(v.size()>=60&&v.size()<=126&&Q>=1&&isfinite(Q),"empirical history");
    array<int,36> diff{};
    for(auto& row:v){
        double z=row.e/Q;
        for(int j=0;j<2;++j){
            auto through=upper_bound(grid.begin(),grid.end(),j?-z:z)-grid.begin();
            ++diff[18*j];
            if(through<18)--diff[18*j+through];
        }
    }
    Prob p{};
    for(size_t j=0;j<36;++j){
        if(j%18)diff[j]+=diff[j-1];
        p[j]=double(diff[j])/v.size();
    }
    return p;
}
inline void write_prob(ostream& out,const Prob& p,bool lead=true){
    for(size_t i=0;i<p.size();++i)out<<(i||lead?",":"")<<p[i];
    out<<'\n';
}
inline const string chosen_header="date,code,board,size_rank,u,lag,base_date,source,forest,quote,price,eligibility,sign,m,q,z,t,g,w,s0,prior_blend";
inline const string ranks_header="date,code,scope,n,k,k20,rank_z,rank_t,rank_w,rank_g,rank_s0,rank_prior,free_z,free_t,free_g,free_w";
inline const string nav_target="date,code,status,nav";
inline const string nav_checks="date,code";
} // namespace ext
