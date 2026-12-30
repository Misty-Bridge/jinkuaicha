#pragma once
#include <vector>
#include <cstdint>
namespace replay {
using Matrix = std::vector<std::vector<double>>;
Matrix block_proxy(const Matrix& x,const std::vector<double>& y,
                   const std::vector<double>& reference,int reps,std::uint64_t seed);
}
