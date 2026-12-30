// White-box diagnostic adapter only. Reuse the frozen CLS solver without
// running Lasso/temporal CV 12 extra times per fund/week. Isolate all symbols
// and never link these helpers into a service or into the fitted model.
#include "selective_aux.hpp"
#define ml08 auxiliary_model
#include "model.cpp"
#undef ml08

namespace replay {
Matrix block_proxy(const Matrix& x,const std::vector<double>& y,
                   const std::vector<double>& reference,int reps,std::uint64_t seed) {
    using namespace auxiliary_model;
    if(x.size()!=y.size()||y.size()<126||reference.empty())throw std::logic_error("bootstrap inputs");
    std::vector<Row> rows;
    for(size_t i=0;i<x.size();++i)rows.push_back({0,0,y[i],x[i]});
    auto trial=[](const std::vector<Row>& raw){
        Data t(raw);
        return solve(t,t.H,t.b,all(t.b.size()));
    };
    auto measured=trial(rows);
    if(measured.status!="ok"||measured.w.size()!=reference.size())return {};
    for(size_t i=0;i<reference.size();++i)
        if(std::abs(measured.w[i]-reference[i])>1e-10)return {};
    Matrix saved;
    std::mt19937_64 rng(seed);
    for(int b=0;b<reps;b++){
        std::vector<Row> re;
        re.reserve(rows.size());
        while(re.size()<rows.size()){
            auto first=rng()%(rows.size()-19);
            for(size_t j=0;j<20&&re.size()<rows.size();j++)re.push_back(rows[first+j]);
        }
        auto fitted=trial(re);
        if(fitted.status=="ok")saved.push_back(std::move(fitted.w));
    }
    return saved;
}
} // namespace replay
