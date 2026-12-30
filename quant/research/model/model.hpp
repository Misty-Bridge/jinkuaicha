#pragma once
#include <vector>
#include <string>
#include <cstdint>
#include <limits>
namespace ml08 {
using V=std::vector<double>;
using Clock=std::int64_t;
constexpr double NA=std::numeric_limits<double>::quiet_NaN();
struct Row { Clock end,visible; double y; V x; };
struct Fit { std::string status="disabled"; V w; double mse=NA,r2=NA,gap=NA; int iterations=0; };
struct Config { int window=252,pairs=32; bool group=true,sparse=true,temporal=true; double eta=.001; };
struct Week {
 Clock release=0,until=0; std::string series,version; int n=0; Fit cls,stable,lasso,ewls,equal,single,ridge,shrink;
 double alpha=NA,lambda=NA,epsilon=NA,lower=NA;
 std::vector<int> groups; std::vector<V> inner,outer;
};
struct Prediction { std::string status; double cls=NA,stable=NA,lo=NA,hi=NA,inner_lo=NA,inner_hi=NA; };
Week train(const std::string& series,const std::vector<Row>& history,Clock release,Clock until,const Week* prior=nullptr,Config cfg={});
Prediction predict(const Week&,Clock asof,const V& a,double anchor,double dividend=0,double split=1);
struct Flip {std::string status; double lower=NA,upper=NA; V witness;};
Flip flip(const std::vector<Row>& training,const Fit& cls,const V& a,double parity_return);
}
namespace ml08 {
struct Controls {Fit no_time,individual,full,fresh_only;std::vector<int> active;int fresh=0;};
Week train_controls(Controls&,const std::string&,const std::vector<Row>&,Clock,Clock,const Week* prior=nullptr,Config cfg={});
V batch_returns(const std::vector<Fit>&,const V&);
struct Band {double lo=NA,hi=NA,q90=NA;};
Band residual_band(const std::vector<std::pair<Clock,double>>& visible_log_errors,Clock asof,double estimate);
}
