// Local operator inspection only. No schema initialization, raw evidence or write commands.
#include "late.hpp"
#include <charconv>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string_view>
#include <sys/resource.h>
#include <unistd.h>

namespace {
void require(bool ok) {
    if (!ok) throw std::invalid_argument("invalid reader input");
}
std::string parameter(const char* name) {
    auto* v = std::getenv(name);
    require(v && *v);
    return v;
}
template<class T> T digits(std::string_view value) {
    T out{};
    auto end = value.data() + value.size();
    auto parsed = std::from_chars(value.data(), end, out);
    require(parsed.ec == std::errc{} && parsed.ptr == end && value.front() != '-');
    return out;
}
void validate(const std::string& day, const std::string& code) {
    using namespace std::chrono;
    require(day.size() == 10 && day[4] == '-' && day[7] == '-');
    const auto date = year{digits<int>(day.substr(0,4))} /
                      month{digits<unsigned>(day.substr(5,2))} /
                      std::chrono::day{digits<unsigned>(day.substr(8,2))};
    require(date.ok() && int(date.year()) > 0);
    require(code.size() == 6 && code.front() == '1' && digits<unsigned>(code) > 0);
}
void local_only() {
    require(geteuid() != 0);
    for (auto name : {"PGSERVICE","PGSERVICEFILE","PGHOSTADDR","PGPASSWORD","PGOPTIONS"})
        require(!std::getenv(name));
    auto socket = parameter("PGHOST");
    require(socket.starts_with("/") && socket.find(',') == std::string::npos);
    const auto port = digits<unsigned>(parameter("PGPORT"));
    require(port > 0 && port <= 65535);
    for (auto name : {"PGDATABASE","PGUSER"})
        require(parameter(name).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos);
    require(setenv("PGPASSFILE","/dev/null",1) == 0);
}
void readonly(jkc::Pool& pool) {
    auto db = pool.acquire();
    require(db.exec(R"SQL(
        SELECT 1 FROM pg_catalog.pg_roles r WHERE r.rolname=current_user
          AND NOT (r.rolsuper OR r.rolcreaterole OR r.rolcreatedb OR r.rolreplication OR r.rolbypassrls)
          AND NOT pg_catalog.has_schema_privilege('public','CREATE')
          AND NOT pg_catalog.has_any_column_privilege('public.jkc_late_amount','INSERT')
          AND NOT pg_catalog.has_any_column_privilege('public.jkc_late_freeze','INSERT')
    )SQL").size() == 1);
}
}

int main(int argc, char** argv) {
    try {
        rlimit limit{0,0};
        require(setrlimit(RLIMIT_CORE,&limit) == 0);
        require(argc == 4 || argc == 6);
        std::string op = argv[1], date = argv[2], code = argv[3];
        require((argc==4 && (op=="inspect" || op=="current")) || (argc==6 && op=="replay"));
        validate(date,code);
        local_only();
        jkc::Pool pool("options='-c default_transaction_read_only=on -c search_path=pg_catalog'",1);
        readonly(pool);
        jkc::Json result;
        if (op=="inspect") result = jkc::late::inspect(pool,date,code);
        else if (op=="current") result = jkc::late::current(pool,date,code);
        else result = jkc::late::replay(pool,date,code,argv[4],digits<std::int64_t>(argv[5]));
        if (result.is_object()) result.erase("proof");
        std::cout << result.dump() << '\n';
        return 0;
    } catch (...) {
        std::cerr << "supplemental read unavailable\n";
        return 2;
    }
}
