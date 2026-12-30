#pragma once

#include <openssl/bn.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

namespace m22 {
inline void require(bool condition, const std::string& reason) {
    if (!condition) throw std::runtime_error(reason);
}

inline int integer(std::string_view s) {
    int n = 0;
    const auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    require(ec == std::errc{} && p == s.data() + s.size(), "expected integer");
    return n;
}

// Exact positive rational. Decimal conversion never goes through binary floating point.
// OpenSSL is used only as an arbitrary precision integer library.
class Ratio {
    using Big = std::shared_ptr<BIGNUM>;
    Big num_, den_;
    Ratio(Big n, Big d) : num_(std::move(n)), den_(std::move(d)) {}
    static BN_CTX* ctx() {
        thread_local std::unique_ptr<BN_CTX, decltype(&BN_CTX_free)> c(BN_CTX_new(), BN_CTX_free);
        if (!c) throw std::bad_alloc{};
        return c.get();
    }
    static Big digits(const std::string& s) {
        BIGNUM* b = nullptr;
        auto length = BN_dec2bn(&b, s.c_str());
        Big result(b, BN_free);
        require(result && length == static_cast<int>(s.size()) && !BN_is_zero(b), "expected positive decimal");
        return result;
    }
    static Big product(const Big& x, const Big& y) {
        if (BN_is_one(x.get())) return y;
        if (BN_is_one(y.get())) return x;
        Big z(BN_new(), BN_free);
        if (!z || !BN_mul(z.get(), x.get(), y.get(), ctx())) throw std::bad_alloc{};
        return z;
    }
    static Big ten(int k) {
        static const auto powers = [] {
            std::array<Big, 193> result;
            for (int i = 0; i <= 192; ++i) result[i] = digits("1" + std::string(i, '0'));
            return result;
        }();
        return powers.at(static_cast<std::size_t>(k));
    }

public:
    explicit Ratio(std::string_view text) {
        require(!text.empty() && text.size() <= 80, "decimal size");
        auto e = text.find_first_of("eE");
        auto mantissa = text.substr(0, e);
        int exp = 0;
        if (e != text.npos) {
            auto exponent = text.substr(e + 1);
            if (exponent.starts_with('+')) {
                exponent.remove_prefix(1);
                require(!exponent.starts_with('-'), "invalid exponent");
            }
            exp = integer(exponent);
            require(exp >= -128 && exp <= 128, "decimal exponent");
        }
        const auto point = mantissa.find('.');
        require(point != 0 && !mantissa.empty() && mantissa.back() != '.', "expected decimal");
        std::string number;
        for (std::size_t i = 0; i < mantissa.size(); ++i) {
            if (i == point) continue;
            const auto ch = mantissa[i];
            require(ch >= '0' && ch <= '9', "bad decimal character");
            number += ch;
        }
        require(number.size() <= 64, "decimal precision");
        if (point != mantissa.npos) exp -= static_cast<int>(mantissa.size() - point - 1);
        while (number.size() > 1 && number.back() == '0') {
            number.pop_back();
            ++exp;
        }
        num_ = product(digits(number), ten(std::max(0, exp)));
        den_ = ten(std::max(0, -exp));
    }
    friend Ratio operator/(const Ratio& x, const Ratio& y) {
        return {product(x.num_, y.den_), product(x.den_, y.num_)};
    }
    friend Ratio operator*(const Ratio& x, const Ratio& y) {
        return {product(x.num_, y.num_), product(x.den_, y.den_)};
    }
    friend int compare(const Ratio& a, const Ratio& b) {
        if (a.den_.get() == b.den_.get()) return BN_cmp(a.num_.get(), b.num_.get());
        BN_CTX* c = ctx();
        BN_CTX_start(c);
        BIGNUM* x = BN_CTX_get(c);
        BIGNUM* y = BN_CTX_get(c);
        if (!x || !y || !BN_mul(x, a.num_.get(), b.den_.get(), c) ||
            !BN_mul(y, b.num_.get(), a.den_.get(), c)) {
            BN_CTX_end(c);
            throw std::bad_alloc{};
        }
        const int r = BN_cmp(x, y);
        BN_CTX_end(c);
        return r;
    }
    friend bool operator<(const Ratio& a, const Ratio& b) { return compare(a,b) < 0; }
    friend bool operator==(const Ratio& a, const Ratio& b) { return compare(a,b) == 0; }
};
} // namespace m22
