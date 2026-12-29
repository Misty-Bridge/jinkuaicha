#include "internal.hpp"
#include <argon2.h>
#include <crypt.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <semaphore>

namespace jkc::identity {
namespace {
constexpr auto lower_hex = "0123456789abcdef";
std::string hex(const unsigned char* data, std::size_t n) {
    std::string out(n * 2, '0');
    for (std::size_t i = 0; i < n; ++i) {
        out[2 * i] = lower_hex[data[i] >> 4];
        out[2 * i + 1] = lower_hex[data[i] & 15];
    }
    return out;
}
bool ascii_alnum(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}
bool lower_hex_digit(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}
std::string trim(std::string v) {
    auto i = v.find_first_not_of(" \t\r\n");
    return i == std::string::npos ? "" : v.substr(i, v.find_last_not_of(" \t\r\n") - i + 1);
}
std::size_t chars(const std::string& v) {
    return std::count_if(v.begin(), v.end(), [](unsigned char c) { return (c & 0xc0) != 0x80; });
}
// At most two memory-hard operations per process, even on abandoned connections.
class Slot {
    inline static std::counting_semaphore<2> slots{2};
public:
    Slot() { require(slots.try_acquire(), 429); }
    ~Slot() { slots.release(); }
};
constexpr std::uint32_t memory = 19456;
constexpr std::uint32_t rounds = 2;
constexpr std::uint32_t threads = 1;

bool supported_argon(std::string_view value) {
    // Bound every parameter before passing a pre-existing PHC string to the library.
    constexpr std::string_view prefix = "$argon2id$v=19$m=";
    if (value.size() > 200 || !value.starts_with(prefix)) return false;
    value.remove_prefix(prefix.size());
    auto number = [&value](std::string_view sep, unsigned int max) {
        unsigned int n = 0;
        const auto* end = value.data() + value.size();
        auto [at, ec] = std::from_chars(value.data(), end, n);
        if (ec != std::errc{} || !n || n > max) return false;
        value.remove_prefix(at - value.data());
        if (!value.starts_with(sep)) return false;
        value.remove_prefix(sep.size());
        return true;
    };
    return number(",t=", 65536) && number(",p=", 6) && number("$", 4);
}
} // namespace

bool enabled(const char* key) {
    const auto* value = std::getenv(key);
    return value && std::string_view(value) == "1";
}
bool valid_uuid(std::string_view v) {
    if (v.size() != 36) return false;
    for (size_t i = 0; i < v.size(); ++i)
        if ((i == 8 || i == 13 || i == 18 || i == 23) ? v[i] != '-' : !lower_hex_digit(v[i])) return false;
    return true;
}
bool valid_code(std::string_view v) {
    return v.size() == 6 && v.find_first_not_of("0123456789") == std::string_view::npos;
}
bool token_shape(std::string_view raw) {
    return raw.size() == 64 && std::all_of(raw.begin(), raw.end(), lower_hex_digit);
}
std::string secret() {
    std::array<unsigned char,32> key{};
    require(RAND_bytes(key.data(), key.size()) == 1, 503);
    auto encoded = hex(key.data(), key.size());
    OPENSSL_cleanse(key.data(), key.size());
    return encoded;
}
std::string digest(std::string_view raw) {
    std::array<unsigned char,EVP_MAX_MD_SIZE> buf{};
    unsigned int n = 0;
    require(EVP_Digest(raw.data(), raw.size(), buf.data(), &n, EVP_sha256(), nullptr) == 1 && n == 32, 503);
    return hex(buf.data(), n);
}
std::string bearer(const httplib::Request& req) {
    require(req.get_header_value_count("Authorization") == 1, 401);
    const auto h = req.get_header_value("Authorization");
    require(h.starts_with("Bearer ") && token_shape(std::string_view(h).substr(7)), 401);
    return digest(std::string_view(h).substr(7));
}
std::string normalize_email(std::string raw) {
    auto s = trim(std::move(raw));
    require(s.size() <= 254);
    for (auto& c : s) {
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    }
    const auto pos = s.find('@');
    require(pos != std::string::npos && pos > 0 && pos <= 64 && pos + 3 < s.size());
    require(s.front() != '.' && s[pos-1] != '.' && s.find("..") == std::string::npos);
    for (size_t i = 0; i < pos; ++i)
        require(ascii_alnum(s[i]) || std::string_view(".!#$%&'*+-/=?^_{}|~").find(s[i]) != std::string_view::npos);
    bool dotted = false;
    unsigned int n = 0;
    for (size_t i = pos + 1; i < s.size(); ++i) {
        if (s[i] == '.') {
            require(n > 0 && s[i-1] != '-');
            n = 0;
            dotted = true;
        } else {
            require(ascii_alnum(s[i]) || (s[i] == '-' && n));
            require(++n <= 63);
        }
    }
    require(dotted && n > 0 && s.back() != '-');
    return s;
}
std::string nickname(const Json& j) {
    require(j.is_string());
    auto n = trim(j.get<std::string>());
    require(chars(n) <= 32 && n.find_first_of("<>") == std::string::npos);
    for (unsigned char c : n) require(c >= 32 && c != 127);
    return n;
}
void check_new_password(const std::string& p) {
    require(p.size() <= 512 && p.find('\0') == p.npos && chars(p) >= 12 && chars(p) <= 128);
}
std::string hash_verified(const std::string& p) {
    Slot limit;
    std::array<unsigned char,16> salt{};
    std::array<char,192> encoded{};
    require(RAND_bytes(salt.data(), salt.size()) == 1, 503);
    require(argon2id_hash_encoded(rounds, memory, threads, p.data(), p.size(),
            salt.data(), salt.size(), 32, encoded.data(), encoded.size()) == ARGON2_OK, 503);
    return encoded.data();
}
std::string new_hash(const std::string& p) {
    check_new_password(p);
    return hash_verified(p);
}
bool legacy_password(std::string_view s) {
    if (s.size() != 60 || !(s.starts_with("$2a$") || s.starts_with("$2b$") || s.starts_with("$2y$")) ||
        s[6] != '$' || s[4] < '0' || s[4] > '1' || s[5] < '0' || s[5] > '9') return false;
    const int cost = 10*(s[4]-'0') + s[5]-'0';
    return cost >= 4 && cost <= 14 && std::all_of(s.begin()+7,s.end(),[](char c) {
        return ascii_alnum(c) || c == '.' || c == '/';
    });
}
void verify_password(const std::string& p, const std::string& hash) {
    require(!p.empty() && p.size() <= 512 && p.find('\0') == p.npos, 401);
    Slot limit;
    bool valid = false;
    if (supported_argon(hash)) {
        valid = argon2id_verify(hash.c_str(), p.data(), p.size()) == ARGON2_OK;
    } else if (legacy_password(hash)) {
        require(p.size() <= 72, 401);
        auto data = std::make_unique<crypt_data>();
        auto* value = crypt_r(p.c_str(), hash.c_str(), data.get());
        valid = value && std::strlen(value)==hash.size() &&
            CRYPTO_memcmp(value,hash.data(),hash.size())==0;
        OPENSSL_cleanse(data.get(),sizeof(*data));
    } else {
        // Unknown, closed and pending accounts take the regular Argon2 path as well.
        std::array<unsigned char,16> salt{};
        std::array<unsigned char,32> out{};
        (void)argon2id_hash_raw(rounds,memory,threads,p.data(),p.size(),salt.data(),salt.size(),out.data(),out.size());
        OPENSSL_cleanse(out.data(),out.size());
    }
    require(valid,401);
}
} // namespace jkc::identity
