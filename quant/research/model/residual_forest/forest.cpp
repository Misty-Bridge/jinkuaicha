#include "forest.hpp"
#include <openssl/sha.h>
#include <algorithm>
#include <fstream>
#include <locale>
#include <sstream>
#include <utility>

namespace rf21 {
namespace {
void demand(bool ok,const char *what) {
    if (!ok) throw std::invalid_argument(what);
}
std::string digest(const std::string& text) {
    unsigned char md[SHA256_DIGEST_LENGTH];
    demand(SHA256(reinterpret_cast<const unsigned char*>(text.data()),text.size(),md)!=nullptr,"SHA256");
    constexpr char hex[]="0123456789abcdef";
    std::string result(2*SHA256_DIGEST_LENGTH,'0');
    for(std::size_t i=0;i<SHA256_DIGEST_LENGTH;++i) {
        result[2*i]=hex[md[i]>>4];
        result[2*i+1]=hex[md[i]&15];
    }
    return result;
}
template<class T> T read(std::istream& in) {
    T value{};
    demand(bool(in>>value),"malformed model");
    return value;
}
void key(std::istream& in,const char *expected) {
    demand(read<std::string>(in)==expected,"model format");
}
Tails probabilities(std::istream& in,int n) {
    Tails v;
    for(double& z:v) {
        z=read<double>(in);
        demand(std::isfinite(z) && 0.<=z && z<=1.,"invalid probability");
        const auto count=std::round(z*n);
        demand(std::abs(z*n-count)<1.e-7,"non-empirical leaf");
    }
    validate_tails(v);
    demand(v[0]+v[18]>=1.-1.e-12,"incompatible zero thresholds");
    for(std::size_t i=1;i<18;++i)
        demand(v[i]+v[i+18]<=1.+1.e-12,"incompatible signs");
    return v;
}
}
void validate_tails(Tails& p) {
    for(std::size_t i=0;i<p.size();++i) {
        demand(std::isfinite(p[i]) && p[i]>=0 && p[i]<=1,"invalid probability");
        if(i%grid.size()!=0 && p[i]>p[i-1]) {
            demand(p[i]-p[i-1]<1.e-12,"increasing tail");
            p[i]=p[i-1];
        }
    }
}
double interpolate(const Tails& p,int sign,double z) {
    demand((sign==1 || sign==-1) && std::isfinite(z) && z>=0,"invalid interpolation");
    const auto offset=sign==1 ? 0u : grid.size();
    const auto it=std::lower_bound(grid.begin(),grid.end(),z);
    const std::size_t j=std::min<std::size_t>(it-grid.begin(),grid.size()-1);
    const double b=p[offset+j];
    demand(std::isfinite(b) && b>=0 && b<=1,"invalid upper knot");
    if (z>=grid[j]) return b;
    const double a=p[offset+j-1];
    demand(std::isfinite(a) && a>=b && a<=1,"invalid lower knot");
    return a+(b-a)*((z-grid[j-1])/(grid[j]-grid[j-1]));
}

Forest Forest::load(const std::filesystem::path& path,std::string_view expected) {
    demand(expected.size()==64 && expected.find_first_not_of("0123456789abcdef")==std::string_view::npos,
           "model digest must be lowercase hexadecimal");
    std::ifstream stream(path,std::ios::binary|std::ios::ate);
    const auto bytes=stream.tellg();
    demand(bytes>0 && bytes<=32*1024*1024,"model length");
    std::string text(static_cast<std::size_t>(bytes),'\0');
    stream.seekg(0);
    demand(bool(stream.read(text.data(),bytes)) && stream.peek()==std::char_traits<char>::eof(),"model read");
    demand(digest(text)==expected,"model digest mismatch");
    std::istringstream in(std::move(text));
    in.imbue(std::locale::classic());
    key(in,"RF21");
    for(int c:{1,64,13,36,8,256,9,20261230}) demand(read<int>(in)==c,"different model specification");
    const int n=read<int>(in);
    demand(n>=256 && n<=10000000,"training count");
    key(in,"GRID");
    for(double x:grid) demand(read<double>(in)==x,"grid");
    key(in,"MEAN");
    Forest model;
    model.count_=n;
    model.mean_=probabilities(in,n);
    for(std::size_t i=0;i<model.trees_.size();++i) {
        key(in,"TREE");
        demand(read<int>(in)==int(i),"tree order");
        const int count=read<int>(in);
        demand(count>0 && count<=511 && count%2,"node count");
        Tree& t=model.trees_[i];
        t.nodes.resize(count);
        t.leaves.reserve((count+1)/2);
        std::vector<int> size(count),depth(count,-1);
        depth[0]=0;
        Tails positive{};
        for(int j=0;j<count;++j) {
            auto type=read<std::string>(in);
            demand(read<int>(in)==j && depth[j]>=0,"disconnected or unordered tree");
            const int entries=read<int>(in);
            demand(entries>=256 && entries<=n && (j!=0 || entries==n),"node population");
            size[j]=entries;
            if(type=="N") {
                auto feature=read<int>(in);
                auto threshold=read<double>(in);
                auto left=read<int>(in),right=read<int>(in);
                demand(0<=feature && feature<13 && std::isfinite(threshold) &&
                       std::abs(threshold)<=std::numeric_limits<float>::max(),"invalid split");
                demand(depth[j]<8 && j<left && left<right && right<count &&
                       depth[left]<0 && depth[right]<0,"tree topology");
                depth[left]=depth[right]=depth[j]+1;
                t.nodes[j]={feature,left,right,-1,threshold};
            } else {
                demand(type=="L","node tag");
                const auto p=probabilities(in,entries);
                for(std::size_t k=0;k<p.size();++k) positive[k]+=std::round(p[k]*entries);
                t.nodes[j]={-1,-1,-1,int(t.leaves.size()),0.};
                t.leaves.push_back(p);
            }
        }
        for(int j=0;j<count;++j) {
            const Node& a=t.nodes[j];
            if(a.feature>=0) demand(size[j]==size[a.left]+size[a.right],"node conservation");
        }
        for(std::size_t k=0;k<positive.size();++k)
            demand(positive[k]==std::round(model.mean_[k]*n),"bootstrap or target mismatch");
    }
    key(in,"END");
    in>>std::ws;
    demand(in.eof(),"trailing model bytes");
    return model;
}

Tails Forest::predict_features(const Vector& x) const {
    for(float a:x) demand(std::isfinite(a),"nonfinite binary32 input");
    Tails out{};
    for(const auto& t:trees_) {
        const Node* node=&t.nodes.front();
        while(node->feature>=0) {
            const bool left=double(x[node->feature])<=node->threshold;
            node=&t.nodes[left?node->left:node->right];
        }
        const auto& p=t.leaves[node->leaf];
        for(std::size_t k=0;k<p.size();++k) out[k]+=p[k];
    }
    for(double& z:out) z/=64.;
    validate_tails(out);
    return out;
}
std::size_t Forest::nodes() const noexcept {
    std::size_t n=0;
    for(const auto& t:trees_) n+=t.nodes.size();
    return n;
}
std::size_t Forest::leaves() const noexcept {
    std::size_t n=0;
    for(const auto& t:trees_) n+=t.leaves.size();
    return n;
}
std::size_t Forest::memory_bytes() const noexcept {
    std::size_t bytes=sizeof(*this);
    for(const auto& t:trees_)
        bytes+=t.nodes.capacity()*sizeof(Node)+t.leaves.capacity()*sizeof(Tails);
    return bytes;
}
} // namespace rf21
