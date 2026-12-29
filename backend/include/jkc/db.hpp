#pragma once

#include <libpq-fe.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace jkc {
using Json = nlohmann::json;
using Params = std::vector<std::optional<std::string>>;

class DbError : public std::runtime_error {
    std::string code_;
public:
    explicit DbError(std::string code);
    const std::string& sqlstate() const noexcept { return code_; }
};

class Result {
    std::unique_ptr<PGresult, decltype(&PQclear)> data_;
    int column(std::string_view key) const;
public:
    explicit Result(PGresult* result);
    std::size_t size() const noexcept;
    bool empty() const noexcept { return size() == 0; }
    std::optional<std::string> maybe(std::size_t row, std::string_view col) const;
    std::string get(std::size_t row, std::string_view col) const;
    std::size_t affected() const;
    Json json(std::size_t row, std::string_view col) const;
};

struct PoolState;
class Pool;
class Connection {
    friend class Pool;
    friend class Transaction;
    std::shared_ptr<PoolState> pool_;
    PGconn* conn_;
    Connection(std::shared_ptr<PoolState> state, PGconn* conn);
public:
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    Connection(Connection&&) = delete;
    ~Connection();
    bool in_transaction() const noexcept;
    Result exec(std::string_view sql, const Params& params = {});
};

class Pool {
    std::shared_ptr<PoolState> state_;
public:
    explicit Pool(std::string conninfo, std::size_t max = 4);
    [[nodiscard]] Connection acquire(std::chrono::milliseconds timeout = std::chrono::seconds(5));
};

class Transaction {
    Connection& db_;
    bool finished_ = false;
public:
    explicit Transaction(Connection& db);
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    void commit();
    void rollback();
    ~Transaction();
};
} // namespace jkc
