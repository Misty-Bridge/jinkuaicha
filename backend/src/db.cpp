#include "jkc/db.hpp"
#include <charconv>
#include <condition_variable>
#include <mutex>

namespace jkc {
namespace {
void check_text(std::string_view s) {
    if (s.find('\0') != s.npos) throw std::invalid_argument("embedded NUL in database input");
}
void discard_notice(void*, const char*) {}
} // namespace

// Drivers can include SQL, parameters and credentials in diagnostic strings.
// Surface SQLSTATE only, including for failed connects.
DbError::DbError(std::string code)
    : std::runtime_error("database error: " + code), code_(std::move(code)) {}

Result::Result(PGresult* r) : data_(r, PQclear) {
    if (!r) throw DbError("08006");
    const auto status = PQresultStatus(r);
    if (status != PGRES_TUPLES_OK && status != PGRES_COMMAND_OK) {
        const auto* state = PQresultErrorField(r, PG_DIAG_SQLSTATE);
        throw DbError(state ? state : "08006");
    }
}
std::size_t Result::size() const noexcept { return PQntuples(data_.get()); }
int Result::column(std::string_view key) const {
    check_text(key);
    const int c = PQfnumber(data_.get(), std::string(key).c_str());
    if (c < 0) throw DbError("42703");
    return c;
}
std::optional<std::string> Result::maybe(std::size_t row, std::string_view col) const {
    if (row >= size()) throw DbError("02000");
    const int c = column(col);
    if (PQgetisnull(data_.get(), static_cast<int>(row), c)) return std::nullopt;
    return PQgetvalue(data_.get(), static_cast<int>(row), c);
}
std::string Result::get(std::size_t row, std::string_view col) const {
    auto value = maybe(row, col);
    if (!value) throw DbError("22004");
    return std::move(*value);
}
std::size_t Result::affected() const {
    std::string_view s(PQcmdTuples(data_.get()));
    if (s.empty()) return 0;
    std::size_t count{};
    const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), count);
    if (error != std::errc() || end != s.data() + s.size()) throw DbError("22003");
    return count;
}
Json Result::json(std::size_t row, std::string_view col) const {
    const auto v = maybe(row, col);
    return v ? Json::parse(*v) : Json(nullptr);
}

struct PoolState {
    std::mutex mutex;
    std::condition_variable changed;
    std::string dsn;
    const std::size_t limit;
    std::size_t total = 0;
    std::vector<PGconn*> idle;
    PoolState(std::string text, std::size_t n) : dsn(std::move(text)), limit(n) {
        check_text(dsn);
        if (n == 0 || n > 256) throw std::invalid_argument("invalid connection limit");
        idle.reserve(n);
    }
    ~PoolState() {
        for (auto* conn : idle) PQfinish(conn);
    }
    void release(PGconn* conn) noexcept {
        if (conn && PQtransactionStatus(conn) != PQTRANS_IDLE) {
            auto* r = PQexec(conn, "ROLLBACK");
            PQclear(r);
        }
        if (conn && (PQstatus(conn) != CONNECTION_OK || PQtransactionStatus(conn) != PQTRANS_IDLE)) {
            PQfinish(conn);
            conn = nullptr;
        }
        {
            std::lock_guard lock(mutex);
            if (conn) idle.push_back(conn);
            else --total;
        }
        changed.notify_one();
    }
};

Pool::Pool(std::string conninfo, std::size_t max)
    : state_(std::make_shared<PoolState>(std::move(conninfo), max)) {}
Connection Pool::acquire(std::chrono::milliseconds timeout) {
    auto& s = *state_;
    std::unique_lock lock(s.mutex);
    if (!s.changed.wait_for(lock, timeout, [&] { return !s.idle.empty() || s.total < s.limit; }))
        throw DbError("53300");
    while (!s.idle.empty()) {
        PGconn* conn = s.idle.back();
        s.idle.pop_back();
        if (PQstatus(conn) == CONNECTION_OK) return Connection(state_, conn);
        PQfinish(conn);
        --s.total;
    }
    ++s.total;
    lock.unlock();
    // Existing local PG service files and peer sockets work with libpq's normal parameters.
    const char* names[] = {"dbname", "connect_timeout", "fallback_application_name", nullptr};
    const char* values[] = {s.dsn.c_str(), "4", "jkc", nullptr};
    std::unique_ptr<PGconn, decltype(&PQfinish)> connection(
        PQconnectdbParams(names, values, 1), PQfinish);
    try {
        auto* conn = connection.get();
        if (!conn || PQstatus(conn) != CONNECTION_OK) throw DbError("08001");
        PQsetNoticeProcessor(conn, discard_notice, nullptr);
        // Role limits and connection options are upper bounds too. pg_settings
        // exposes all three values in ms regardless of the caller's display unit.
        // Only tighten unlimited or larger settings. Leave read-only mode intact.
        Result initialized(PQexec(conn, R"SQL(
            SET client_encoding='UTF8';
            SET TIME ZONE 'Asia/Shanghai';
            SET datestyle='ISO, YMD';
            SELECT CASE WHEN s.setting::integer=0 OR s.setting::integer>cap.ms
                     THEN pg_catalog.set_config(s.name,cap.ms::text,false)
                     ELSE s.setting END
            FROM pg_catalog.pg_settings s
            JOIN (VALUES ('statement_timeout',15000),('lock_timeout',3000),
                         ('idle_in_transaction_session_timeout',20000)) cap(name,ms)
              ON cap.name=s.name AND s.unit='ms'
        )SQL"));
        if (initialized.size()!=3) throw DbError("08001");
        return Connection(state_, connection.release());
    } catch (...) {
        s.release(nullptr);
        throw;
    }
}
Connection::Connection(std::shared_ptr<PoolState> state, PGconn* conn)
    : pool_(std::move(state)), conn_(conn) {}
Connection::~Connection() { pool_->release(conn_); }
bool Connection::in_transaction() const noexcept {
    return PQtransactionStatus(conn_)==PQTRANS_INTRANS;
}
Result Connection::exec(std::string_view sql, const Params& params) {
    check_text(sql);
    if (params.size() > 65535) throw std::length_error("too many parameters");
    std::vector<const char*> values;
    values.reserve(params.size());
    for (const auto& value : params) {
        if (value) check_text(*value);
        values.push_back(value ? value->c_str() : nullptr);
    }
    return Result(PQexecParams(conn_, std::string(sql).c_str(), static_cast<int>(values.size()),
                               nullptr, values.data(), nullptr, nullptr, 0));
}
Transaction::Transaction(Connection& db) : db_(db) {
    if (PQtransactionStatus(db_.conn_) != PQTRANS_IDLE) throw DbError("25001");
    db_.exec("BEGIN");
}
Transaction::~Transaction() {
    if (!finished_) {
        try { rollback(); } catch (...) { /* checked again at pool release */ }
    }
}
void Transaction::commit() {
    if (finished_) throw DbError("25000");
    if (PQtransactionStatus(db_.conn_) != PQTRANS_INTRANS) throw DbError("25P02");
    db_.exec("COMMIT");
    finished_ = true;
}
void Transaction::rollback() {
    if (finished_) throw DbError("25000");
    db_.exec("ROLLBACK");
    finished_ = true;
}
} // namespace jkc
