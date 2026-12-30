// Local, read-only smoke test. Never accept a remote URL, cookies or credentials.
// Diagnostics identify the failing stage, never a response body.
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cctype>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using Json = nlohmann::json;
using View = std::string_view;

void require(bool ok) {
    if (!ok) throw std::runtime_error("invalid response");
}

Json fetch(httplib::Client& client, const std::string& path, std::size_t cap) {
    std::string body;
    auto reply = client.Get(path, [&](const httplib::Response& res) {
        auto type = res.get_header_value("Content-Type");
        if (const auto param = type.find(';'); param != std::string::npos) type.resize(param);
        std::transform(type.begin(), type.end(), type.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        return res.status == 200 && res.get_header_value_count("Content-Type") == 1 &&
               res.get_header_value_count("Cache-Control") == 1 &&
               type == "application/json" && res.get_header_value("Cache-Control") == "no-store";
    }, [&](const char* data, std::size_t n) {
        if (n > cap - body.size()) return false;
        body.append(data, n);
        return true;
    });
    require(reply && reply->status == 200 && !body.empty());
    // Reject ambiguous duplicate keys, excessive nesting and trailing data.
    std::vector<std::set<std::string>> keys;
    auto parsed = Json::parse(body, [&](int depth, Json::parse_event_t event, Json& value) {
        require(depth <= 32);
        if (event == Json::parse_event_t::object_start) keys.emplace_back();
        if (event == Json::parse_event_t::key)
            require(!keys.empty() && keys.back().insert(value.get<std::string>()).second);
        if (event == Json::parse_event_t::object_end) keys.pop_back();
        return true;
    });
    require(parsed.is_object());
    return parsed;
}

void success(const Json& body) {
    const auto& code = body.at("code");
    require(code.is_number_integer() && code == 0 && body.contains("data"));
}

std::string ready(const Json& state, View role) {
    require(state.at("status") == "ok");
    auto needed = [&](const char* key, bool on) {
        require(on ? state.at(key) == true : !state.contains(key));
    };
    needed("market", role != "identity");
    needed("identity", role != "market");
    needed("modules", role == "modules");
    if (role == "identity") return {};
    const auto day = state.at("latest_trading_date").get<std::string>();
    require(day.size() == 10 && day[4] == '-' && day[7] == '-');
    int y = 0, m = 0, d = 0;
    auto number = [&](int& result, int offset, int length) {
        const char* end = day.data() + offset + length;
        auto parsed = std::from_chars(day.data() + offset, end, result);
        require(parsed.ec == std::errc{} && parsed.ptr == end && result > 0);
    };
    number(y, 0, 4);
    number(m, 5, 2);
    number(d, 8, 2);
    require((std::chrono::year(y) / m / d).ok());
    return day;
}

void board(httplib::Client& client, const std::string& day, const char* mode, int size) {
    auto body = fetch(client, "/api/v1/funds?page=1&size=" + std::to_string(size) +
                      "&filter_mode=" + mode, 16 * 1024 * 1024);
    success(body);
    const auto& rows = body.at("data");
    const auto& meta = body.at("meta");
    require(rows.is_array() && !rows.empty() && rows.size() <= static_cast<std::size_t>(size));
    require(meta.at("total").is_number_unsigned() && meta.at("total") == rows.size() &&
            meta.at("page") == 1 && meta.at("size") == size && meta.at("latest_trading_date") == day);
    std::set<std::string> codes;
    for (const auto& row : rows) {
        auto code = row.at("code").get<std::string>();
        require(code.size() == 6 && code.find_first_not_of("0123456789") == std::string::npos &&
                codes.insert(code).second && !row.at("name").get<std::string>().empty());
        require(row.at("category") == (View(mode) == "lof" ? "LOF" : "ETF"));
        for (const char* key : {"price", "nav", "premium_rate"})
            require(row.at(key).is_null() || row.at(key).is_number());
        require(row.at("is_stale").is_boolean());
        if (!row.at("premium_rate").is_null()) {
            require(row.at("is_stale") == false && row.at("price_date") == day);
            require(row.at("price").is_number() && row.at("price") > 0 &&
                    row.at("nav").is_number() && row.at("nav") > 0);
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    View role = argc > 1 ? argv[1] : "";
    View port = argc > 2 ? argv[2] : "";
    int n = 0;
    auto [end, ec] = std::from_chars(port.data(), port.data() + port.size(), n);
    if ((argc != 3 && argc != 4) || (role != "market" && role != "identity" && role != "modules") ||
        (argc == 4 && (role != "market" || View(argv[3]) != "--boards")) ||
        ec != std::errc{} || end != port.data() + port.size() || n < 1024 || n > 65535) {
        std::cerr << "usage: jkc_probe market|identity|modules PORT [--boards (market only)]\n";
        return 2;
    }
    const char* stage = "liveness";
    try {
        httplib::Client client("127.0.0.1", n);
        client.set_follow_location(false);
        client.set_connection_timeout(1, 0);
        client.set_read_timeout(3, 0);
        client.set_max_timeout(6000);
        constexpr auto limit = 16 * 1024;
        require(fetch(client, "/healthz", limit).at("status") == "alive");
        stage = "readiness";
        const auto day = ready(fetch(client, "/readyz", limit), role);
        stage = "API health";
        auto health = fetch(client, "/api/v1/health", limit);
        success(health);
        require(ready(health.at("data"), role) == day);
        if (argc == 4) {
            stage = "LOF";
            board(client, day, "lof", 600);
            stage = "ETF";
            board(client, day, "etf", 2400);
        }
        std::cout << role << " health" << (argc == 4 ? " and public boards" : "") << " verified\n";
        return 0;
    } catch (...) {
        std::cerr << "probe failed at " << stage << '\n';
        return 1;
    }
}
