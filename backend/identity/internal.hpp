#pragma once

#include "jkc/http.hpp"
#include <functional>
#include <initializer_list>
#include <set>

namespace jkc::identity {
struct Failure {
    int status;
};
inline void require(bool valid, int status = 400) {
    if (!valid) throw Failure{status};
}
bool enabled(const char* key);
std::string digest(std::string_view raw);
std::string secret();
bool token_shape(std::string_view raw);
std::string bearer(const httplib::Request&);
std::string normalize_email(std::string raw);
std::string nickname(const Json& value);
std::string hash_verified(const std::string& password);
std::string new_hash(const std::string& password);
void check_new_password(const std::string& password);
void verify_password(const std::string& password, const std::string& stored);
bool legacy_password(std::string_view hash);
bool valid_uuid(std::string_view value);
bool valid_code(std::string_view code);
Json parse_json(std::string_view data, size_t max_size, int depth = 12);
Json body(const httplib::Request&, std::initializer_list<std::string_view> required);
std::string str(const Json&, const char* key);
void check_settings(const Json&);
std::string cleaned_png(std::string_view original);
bool has_png();
void throttle(Pool&, std::string_view operation, const std::string& email, int limit);
void revoke(Connection&,const std::string& id);
Json self(Connection&,const std::string& digest,bool lock);
void ok(httplib::Response&,const Json&);
using Handler=std::function<void(const httplib::Request&,httplib::Response&,Pool&)>;
httplib::Server::Handler guard(Pool&, Handler);
void add_challenges(httplib::Server&,Pool&);
void add_account(httplib::Server&,Pool&);
void add_avatar(httplib::Server&,Pool&);
void add_profile(httplib::Server&,Pool&);

struct Features {
    bool mail;
    bool signup;
    bool avatars;
    bool admin;
};
Features features();
} // namespace jkc::identity
