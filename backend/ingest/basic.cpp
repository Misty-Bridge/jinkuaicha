#include "jkc/ingest/basic.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cctype>
#include <iconv.h>
#include <limits>
#include <openssl/sha.h>
#include <stdexcept>
#include <utility>

namespace jkc::ingest {
namespace {
using View = std::string_view;

bool ascii_digit(char c) { return c >= '0' && c <= '9'; }
bool blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

int number(View s) {
    int value{};
    auto [ptr, err] = std::from_chars(s.data(), s.data() + s.size(), value);
    return err == std::errc{} && ptr == s.data() + s.size() ? value : -1;
}

void replace_all(std::string& target, View key, View value) {
    std::string out;
    std::size_t last = 0;
    for (auto i = target.find(key); i != View::npos; i = target.find(key, last)) {
        out.append(target, last, i - last);
        out.append(value);
        last = i + key.size();
    }
    if (last) {
        out.append(target, last);
        target.swap(out);
    }
}

std::string convert(View bytes, const char* charset) {
    iconv_t cd = iconv_open("UTF-8", charset);
    if (cd == (iconv_t)-1) return {};
    std::string s(bytes.size() * 4 + 1, '\0');
    auto* from = const_cast<char*>(bytes.data());
    auto* to = s.data();
    auto left = bytes.size(), available = s.size();
    const auto rc = iconv(cd, &from, &left, &to, &available);
    iconv_close(cd);
    if (rc != 0 || left != 0) return {};
    s.resize(s.size() - available);
    return s;
}

std::string ascii_lower(View s) {
    std::string r(s);
    for (auto& c : r) if (c >= 'A' && c <= 'Z') c += ('a' - 'A');
    return r;
}

void check_identity(const Basic& b, View category) {
    auto code = b.fields.at("基金代码");
    if (!code.starts_with(b.code)) throw std::runtime_error("code_mismatch");
    auto suffix = trim(View(code).substr(6));
    if (!(suffix.empty() || suffix == "（主代码）" || suffix == "(主代码)"))
        throw std::runtime_error("ambiguous_code");
    const auto& name = b.name;
    auto type = b.fields.find("基金类型");
    auto label = ascii_lower(name + (type == b.fields.end() ? "" : type->second));
    const auto count = std::count_if(name.begin(), name.end(),
        [](unsigned char c) { return (c & 0xc0) != 0x80; });
    if (count < 4 || count > 100 || name.find("基金") == View::npos
        || name.find("�") != View::npos || name.find_first_of("<>&") != View::npos
        || std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127; })
        || label.find("货币") != View::npos || label.find("联接") != View::npos)
        throw std::runtime_error("invalid_name");
    const bool etf = label.find("etf") != View::npos || label.find("交易型开放式") != View::npos;
    const bool lof = label.find("lof") != View::npos || label.find("上市开放式") != View::npos;
    if ((category != "ETF" && category != "LOF") ||
        (category == "ETF" && (!etf || lof)) || (category == "LOF" && etf))
        throw std::runtime_error("category_conflict");
}
} // namespace

bool valid_code(std::string_view code) noexcept {
    return code.size() == 6 && std::all_of(code.begin(), code.end(), ascii_digit);
}
std::string fund_market(std::string_view code) {
    if (!valid_code(code) || (code[0] != '1' && code[0] != '5'))
        throw std::invalid_argument("unsupported_fund_code");
    return code[0] == '5' ? "SH" : "SZ";
}
bool iso_day(std::string_view day) noexcept {
    using namespace std::chrono;
    if (day.size() != 10 || day[4] != '-' || day[7] != '-') return false;
    auto y = number(day.substr(0, 4));
    auto m = number(day.substr(5, 2));
    auto d = number(day.substr(8, 2));
    return y >= 1900 && y < 2200 && m > 0 && d > 0 &&
           year_month_day(year(y), month(unsigned(m)), std::chrono::day(unsigned(d))).ok();
}

std::string trim(View text) {
    while (!text.empty() && blank(text.front())) text.remove_prefix(1);
    while (!text.empty() && blank(text.back())) text.remove_suffix(1);
    return std::string(text);
}

std::string sha256(View bytes) {
    constexpr char hex[] = "0123456789abcdef";
    unsigned char digest[SHA256_DIGEST_LENGTH];
    if (!SHA256(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), digest))
        throw std::runtime_error("digest_error");
    std::string result;
    for (auto c : digest) {
        result.push_back(hex[c >> 4]);
        result.push_back(hex[c & 15]);
    }
    return result;
}

std::string decode_page(View bytes, bool prefer_gbk) {
    if (bytes.empty() || bytes.size() > 4 * 1024 * 1024 || bytes.find('\0') != View::npos)
        throw std::runtime_error("invalid_page");
    auto text = convert(bytes, prefer_gbk ? "GB18030" : "UTF-8");
    if (text.empty() && !prefer_gbk) text = convert(bytes, "GB18030");
    if (text.empty()) throw std::runtime_error("invalid_encoding");
    return text;
}

std::string plain_text(View html) {
    std::string result;
    for (std::size_t i = 0; i < html.size(); ++i) {
        if (html[i] != '<') result += html[i];
        else {
            i = html.find('>', i + 1);
            if (i == View::npos) throw std::runtime_error("invalid_tag");
        }
    }
    for (auto space : {"&nbsp;", "&#160;", "　", "\xc2\xa0"}) replace_all(result, space, " ");
    replace_all(result, "&amp;", "&");
    return trim(result);
}

// Extract visible table cells only. The provider sometimes omits </td>.
std::vector<Table> tables(View html) {
    if (html.size() > 4 * 1024 * 1024) throw std::runtime_error("page_too_large");
    const auto lower = ascii_lower(html);
    std::vector<Table> result;
    bool table = false;
    std::size_t cell = View::npos;
    std::size_t cells = 0;
    auto finish = [&](std::size_t pos) {
        if (cell == View::npos) return;
        if (++cells > 25000 || pos - cell > 131072) throw std::runtime_error("cell_limit");
        if (result.back().empty()) result.back().emplace_back();
        result.back().back().push_back(plain_text(html.substr(cell, pos - cell)));
        cell = View::npos;
    };
    for (std::size_t i = 0; (i = lower.find('<', i)) != View::npos;) {
        if (lower.compare(i, 4, "<!--") == 0) {
            auto end = lower.find("-->", i + 4);
            if (end == View::npos) break;
            i = end + 3;
            continue;
        }
        auto end = lower.find('>', i + 1);
        if (end == View::npos) break;
        auto tag = View(lower).substr(i + 1, end - i - 1);
        tag = tag.substr(0, tag.find_first_of(" \t\r\n"));
        if (tag == "script" || tag == "style") {
            auto ending = "</" + std::string(tag) + ">";
            auto close = lower.find(ending, end + 1);
            if (close == View::npos) break;
            i = close + ending.size();
            continue;
        }
        if (tag == "table") {
            finish(i);
            result.emplace_back();
            table = true;
        } else if (table && (tag == "/table" || tag == "td" || tag == "th" || tag == "tr"
                             || tag == "/td" || tag == "/th" || tag == "/tr")) {
            finish(i);
            if (tag == "/table") table = false;
            if (tag == "tr") result.back().emplace_back();
            if (tag == "td" || tag == "th") cell = end + 1;
        }
        i = end + 1;
    }
    return result;
}

Basic parse_basic(View code, View category, View bytes) {
    fund_market(code);
    Basic b{std::string(code), {}, "fundf10_jbgk", sha256(bytes), {}};
    for (const auto& table : tables(decode_page(bytes))) {
        std::map<std::string, std::string> fields;
        for (const auto& row : table) {
            for (std::size_t i = 0; i + 1 < row.size(); i += 2) {
                const auto& k = row[i];
                if (k.empty()) continue;
                auto [it, inserted] = fields.emplace(k, row[i+1]);
                if (!inserted && it->second != row[i+1] && (k == "基金代码" || k == "基金全称"))
                    throw std::runtime_error("duplicate_identity");
            }
        }
        if (!fields.contains("基金全称")) continue;
        if (!b.name.empty() || !fields.contains("基金代码")) throw std::runtime_error("ambiguous_identity");
        b.name = fields.at("基金全称");
        b.fields = std::move(fields);
        check_identity(b, category);
    }
    if (b.name.empty()) throw std::runtime_error("missing_identity");
    return b;
}
} // namespace jkc::ingest
