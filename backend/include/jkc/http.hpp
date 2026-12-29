#pragma once

#include "jkc/db.hpp"
#include <httplib.h>

namespace jkc {
struct Principal {
    std::string id;
    std::string role;
};
void send_json(httplib::Response&, const Json&, int status = 200);
void send_error(httplib::Response&, int status, std::string_view message);
void register_identity(httplib::Server&, Pool&);
std::optional<Principal> authenticate(const httplib::Request&, Pool&);
void register_api(httplib::Server&, Pool&, Pool* identity = nullptr,
                  Pool* modules = nullptr, bool serves_public = true);
} // namespace jkc
