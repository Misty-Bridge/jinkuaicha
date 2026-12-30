#pragma once
#include <array>
#include <cstddef>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace rf21 {
inline constexpr std::array<double,18> grid{0.,.125,.25,.5,.75,1.,1.25,1.5,2.,2.5,3.,4.,6.,8.,12.,16.,32.,64.};
using Vector=std::array<float,13>;
using Tails=std::array<double,36>;
static_assert(sizeof(double)==8 && sizeof(float)==4 &&
              std::numeric_limits<double>::is_iec559 && std::numeric_limits<float>::is_iec559);
struct Fields {
    double q,qh,mae,log_low,log_high;
    int q_n,lag;
    double cls,anchor,plus,minus;
};
inline Vector features(const Fields& f) {
    if (!(f.q>=0 && f.qh>=0 && f.mae>=0 && f.q_n>=60 && f.q_n<=126 &&
          f.lag>=1 && f.lag<=5 && f.log_low<=f.log_high && f.cls>0 && f.anchor>0 &&
          f.plus>=0 && f.minus>=0 && std::isfinite(f.cls) && std::isfinite(f.anchor)))
        throw std::invalid_argument("invalid residual fields");
    const double Q=f.q>1. ? f.q : 1.;
    const double d=10000.*std::log(f.cls/f.anchor);
    // The required order is fixed. Only prediction inputs are binary32.
    const std::array<double,13> values{std::log(Q), f.q/Q, std::log(1.+f.qh), f.mae/Q,
        f.log_low/Q, f.log_high/Q, f.q_n/126., double(f.lag), d, d/Q, std::abs(d)/Q,
        f.plus/Q, f.minus/Q};
    Vector x{};
    for(std::size_t i=0;i<x.size();++i) {
        if (!std::isfinite(values[i]) || std::abs(values[i])>std::numeric_limits<float>::max())
            throw std::invalid_argument("feature outside finite binary32");
        x[i]=static_cast<float>(values[i]);
    }
    return x;
}
inline Tails targets(double error_bp,double q) {
    if (!(q>=0 && std::isfinite(q) && std::isfinite(error_bp)))
        throw std::invalid_argument("nonfinite target");
    const double y=error_bp/(q>1. ? q : 1.);
    Tails r{};
    for(std::size_t i=0;i<grid.size();++i) {
        r[i]=double(y>=grid[i]);
        r[i+grid.size()]=double(-y>=grid[i]);
    }
    return r;
}
double interpolate(const Tails&,int sign,double z);
void validate_tails(Tails&);
class Forest {
    struct Node { int feature,left,right,leaf; double threshold; };
    struct Tree { std::vector<Node> nodes; std::vector<Tails> leaves; };
    std::array<Tree,64> trees_;
    Tails mean_{};
    std::size_t count_{};
    Forest()=default;
public:
    static Forest load(const std::filesystem::path& path,std::string_view expected_sha256);
    const Tails& unconditional() const noexcept { return mean_; }
    std::size_t samples() const noexcept { return count_; }
    std::size_t nodes() const noexcept;
    std::size_t leaves() const noexcept;
    std::size_t memory_bytes() const noexcept;
    Tails predict(const Fields& f) const { return predict_features(features(f)); }
    Tails predict_features(const Vector&) const;
};
} // namespace rf21
