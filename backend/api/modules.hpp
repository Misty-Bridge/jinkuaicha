#pragma once
#include "market.hpp"
#include <atomic>
#include <optional>
#include <string_view>
#include <vector>

namespace jkc::api {
struct DetectorState {
    std::atomic<unsigned long long> scans{0},failures{0},recorded{0},invalid{0};
    std::atomic<bool> last_ok{false};
};
struct Modules {
    Pool& identity;
    Pool& store;
    PublicMarket market;
    bool serves_public;
    bool evaluate;
    bool cache_clear;
    bool refresh;
    std::unique_ptr<Pool> maintenance;
    std::shared_ptr<DetectorState> detector=std::make_shared<DetectorState>();
};
using Features=std::shared_ptr<Modules>;

Json rows(const Result& result);
Json one(const Result& result);
void deleted(Response& response);
void lock_rules(Connection&,const std::string& owner);
std::string identifier(const Request& req);
std::string required_text(const Json& obj,const char* key,std::size_t characters);
std::optional<std::string> description(const Json&);
void allow_keys(const Json&,std::initializer_list<std::string_view> keys);
void register_formulas(Server&,const Features&);
void register_alerts(Server&,const Features&);
void register_admin(Server&,const Features&);
void register_modules(Server&,const PublicMarket&,Pool&,Pool&,bool serves_public);
void evaluate_alerts(const Features&);
} // namespace jkc::api
