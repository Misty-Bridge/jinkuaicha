#pragma once
// Portable adapter for this offline experiment. It replaces the application model header.
// Keep text sign comparisons separate from the continuous basis-point distance.
#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>

namespace exact_decimal {
namespace detail {
struct Positive {
    std::string whole;
    std::string fraction;
    long double value() const {
        const std::string token = fraction.empty() ? whole : whole + "." + fraction;
        long double x{};
        const char* end = token.data() + token.size();
        const auto [next, ec] = std::from_chars(token.data(), end, x, std::chars_format::fixed);
        if (next != end || ec != std::errc{} || !std::isfinite(x) || x <= 0) {
            throw std::invalid_argument("expected a finite positive decimal");
        }
        return x;
    }
};

inline Positive normalized(std::string_view text) {
    const auto point = text.find('.');
    const auto before = text.substr(0, point);
    const auto after = point == text.npos ? std::string_view{} : text.substr(point + 1);
    if (text.size() > 128 || before.empty() || (point != text.npos && after.empty()) ||
        before.find_first_not_of("0123456789") != text.npos ||
        after.find_first_not_of("0123456789") != text.npos) {
        throw std::invalid_argument("expected decimal digits");
    }
    const auto first = before.find_first_not_of('0');
    const auto last = after.find_last_not_of('0');
    if (first == text.npos && last == text.npos) throw std::invalid_argument("zero");
    return {first == text.npos ? "0" : std::string(before.substr(first)),
            last == text.npos ? "" : std::string(after.substr(0, last + 1))};
}

inline int order(const Positive& x, const Positive& y) {
    if (x.whole.size() != y.whole.size()) return x.whole.size() > y.whole.size() ? 1 : -1;
    if (x.whole != y.whole) return x.whole > y.whole ? 1 : -1;
    if (x.fraction == y.fraction) return 0;
    return x.fraction > y.fraction ? 1 : -1;
}
} // namespace detail

inline int sign_decimal(std::string_view p, std::string_view v) {
    return detail::order(detail::normalized(p), detail::normalized(v));
}

struct Result {
    std::string_view status;
    int sign;
    double m;
};

inline Result score(const std::string& estimate, double low, double high,
                    const std::string& quote, double quantile) {
    const auto v = detail::normalized(estimate);
    const auto p = detail::normalized(quote);
    const int sign = detail::order(p, v);
    const auto center = v.value();
    auto observed = p.value();
    const auto rounded = static_cast<double>(center);
    if (!(low > 0 && low <= rounded && rounded <= high && std::isfinite(high)
          && quantile >= 0 && std::isfinite(quantile))) {
        return {"invalid", 0, 0.};
    }
    // Use the already stored interval endpoint at a binary64 boundary.
    const double endpoint = sign > 0 ? high : low;
    if (sign != 0 && static_cast<double>(observed) == endpoint) {
        observed = endpoint == rounded ? center : static_cast<long double>(endpoint);
    }
    const long double relative = std::abs(observed-center) / std::min(observed, center);
    const double bp = static_cast<double>(1e4L * std::log1p(relative));
    if (!std::isfinite(bp)) return {"invalid", 0, 0.};
    return {"ok", sign, bp};
}
} // namespace exact_decimal
