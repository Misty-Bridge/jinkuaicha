#pragma once
#include "jkc/http.hpp"
#include <memory>
#include <mutex>
#include <stdexcept>

namespace jkc::api {
using Request = httplib::Request;
using Response = httplib::Response;
using Server = httplib::Server;
struct Error : std::runtime_error {
    int status;
    Error(int status, const char* text) : std::runtime_error(text), status(status) {}
};
void ok(Response&, const Json& data, const Json& meta = nullptr);
std::string query(const Request&, const char* key, std::string fallback = {}, std::size_t limit = 256);
int integer(const Request&, const char* key, int fallback, int lo, int hi);
std::optional<double> number(const Request&, const char* key);
Json read_object(const Request&,std::size_t maximum=65536);
std::vector<std::string> parse_codes(const std::string&, std::size_t maximum = 50);
bool fund_code(std::string_view code);
Principal require_principal(const Request&, Pool*, bool admin = false);
void register_health(Server&, Pool* market, Pool* identity, Pool* modules = nullptr);
bool stopping() noexcept;
void stop_background() noexcept;
void register_data(Server&, Pool&);
void setup_http(Server&);
} // namespace jkc::api
