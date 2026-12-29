#pragma once

#include <cmath>

namespace jkc::trade {
// Some historical Tencent observations only retain a whole ten-thousand
// yuan amount. Allow a zero there only when even one additional lot, at
// the highest supplied price, stays strictly below that unit. This does
// not reconstruct turnover and must never be used for a measured zero.
inline bool rounded_wan_zero(double highest_price, double lots) {
    if (!(highest_price>0 && highest_price<100 && lots>0 && lots<1'000'000 &&
          lots==std::trunc(lots))) return false;
    const auto price4=std::llround(highest_price*10'000);
    return price4>0 && price4*(static_cast<long long>(lots)+1)<1'000'000;
}
} // namespace jkc::trade
