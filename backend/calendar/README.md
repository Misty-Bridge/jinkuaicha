# 沪深基金交易日历

研究程序只依赖 `calendar_reader.hpp`。读取时传入数据根、年份、独立核准的版本和观察时刻。版本是规范化清单去掉 `version` 后的 SHA-256，和文件字节摘要分开记录。任何无日期、时点超前、缺少双源、年度不全、版本不符的输入都应视为未知。

## 只读构建

在后端源码根目录运行。需要 CMake 3.20、支持 C++20 日历的编译器、OpenSSL Crypto 和 nlohmann_json 3.10 或更高版本。

```sh
cmake -S calendar -B build/calendar -DBUILD_TESTING=ON
cmake --build build/calendar
ctest --test-dir build/calendar --output-on-failure
cmake --install build/calendar --prefix "$HOME/.local"
```

直接使用源码的 CMake 工程可调用 `add_subdirectory` 指向本目录。安装后另一个工程可以使用以下接口。两种方式都无需链接数据库或网络库。

```cmake
find_package(jkc_calendar_reader 1.0 CONFIG REQUIRED)
target_link_libraries(my_reader PRIVATE jkc::calendar_reader)
```

```cpp
#include <calendar_reader.hpp>

std::optional<bool> session(const std::filesystem::path& root, int year,
                            std::string_view day, std::string_view approved_version,
                            std::int64_t as_of_ms) {
    auto cal = jkc::calendar::load(root, year, approved_version, as_of_ms);
    return cal.session(day);
}
```

`ROOT/calendar/YYYY.json` 采用 `cn.exchange.calendar.v1`。文件必须完整、规范化、非符号链接、不超过 64 KiB。调用方提供可信只读目录和单独接受的版本。读取失败抛出异常，日历中没有所查日期时返回 `std::nullopt`。已知休市返回 `false`，开市安排返回 `true`。布尔选项应显式比较值，不能以是否存在代替开市。

日期统一按 Asia/Shanghai 解释，`as_of_ms` 为 Unix 毫秒。首次可用时间取双源核实完成时间。历史回放只能在相应版本可用后使用它。日历不证明实际成交、行情到达或净值披露。

## 可选采集与核验

额外需要 libcurl、Gumbo HTML 解析器、PostgreSQL 客户端开发库和仓库中的 `src/db.cpp`、`include/jkc/db.hpp`。可在 Linux 上直接从当前后端源码构建。使用非系统依赖时，分别指定 `GUMBO_INCLUDE` 和 `GUMBO_ARCHIVE`。

```sh
cmake -S calendar -B build/calendar-sync -DJKC_CALENDAR_SYNC=ON -DBUILD_TESTING=ON
cmake --build build/calendar-sync
ctest --test-dir build/calendar-sync --output-on-failure
```

默认测试只用离线合成输入。有隔离 PostgreSQL 14 测试环境时，可在同步构建时加上 `-DJKC_CALENDAR_PRIVATE_TESTS=ON`。从后端源码根执行 `unshare --net python3 -I -B calendar/tests/storage.py build/calendar-sync/jkc_calendar_pg`，沿用仓库的专用临时数据库测试工具。该测试在无网络路由的独立命名空间内生成虚构闰年数据，并验证只读预览、旧记录与修订保护、角色限制、写后回读和幂等性。

单次采集使用 `jkc_calendar --capture NEW_ABSOLUTE_DIRECTORY YEAR`，要求父目录为可信工作目录，目标尚不存在。一次只请求两份固定交易所页面，拒绝重定向、无效日期和不完整响应。首站失败就停止。同一尝试目录不能重填。输出 `candidate` 及版本，目录内含 `evidence` 下两份原文和采集元数据，以及 `calendar` 下的逐日清单。失败目录中的单源记录不能独立发布。采集不改数据库。原文与运行目录都放在源码之外，不随安装包写入。

2025–2027 解析年度公告，验证年份、发布日期、开闭区间、明确复市日期、周末和两所的一致性。2025 年包含国庆与中秋合并的休市段。后续年度只接受已识别格式的交易所年度安排，页面改版、当年仍未发布或两源不一致时报错，不能按惯常工作日补齐。已发布的临时停市或后续订正需另行核实，不自动改动已登记版本。

在独立复核版本后，依次使用以下命令。路径和版本来自该次受控输入。前两条不会写入数据库。

```sh
jkc_calendar --verify "$ROOT" "$ROOT/evidence" "$YEAR" "$VERSION"
jkc_calendar --preview "$ROOT" "$ROOT/evidence" "$YEAR" "$VERSION"
```

`--verify` 会对两份原文重算逐日清单、核对原始字节摘要、来源、签收时间和版本。完整核对无需数据库。只读 `--preview` 通过 `JKC_CALENDAR_DATABASE_URL` 连接，输出整年逐日差异，包含 `same`、`missing`、`missing_protected`、`conflict` 和 `conflict_protected`。退出码 0 表示完整，3 表示预览不完整，2 表示无法核验或需要人工处理。

## 受限同步

数据库需先具有 `trade_calendar` 和 `archive_daily`。建表和授权分开，由数据库管理角色在评审后分别执行 `schema.sql` 和 `grants.sql`。后者通过 psql 变量 `calendar` 接收独立 NOINHERIT 角色。该角色没有行情任务和归档的写权限，不能更新、删除或截断已有日历。行情写者无需获得日历的写权限。

通过 `JKC_CALENDAR_SYNC_ENABLED=1` 显式启用后，`--fill-missing ROOT EVIDENCE YEAR VERSION` 只插入当前日和未来的缺失日期，同时登记核验清单与两份原文。若当年有冲突、历史缺口、已归档日期缺失或不同版本，则整年回滚。回退时关闭同步并保留原记录。任何需要订正的日历须另立可核实版本，不能删除登记后重填。

`--cycle` 为一次性年度检测调用。自动运行由行情写者现有维护任务负责。它使用独立绝对目录 `JKC_CALENDAR_ROOT` 和独立数据库角色，检查当年，并在 12 月检查下一年。先验已登记证据。未登记时每天每年最多一次探测，遇限、不完整、超时或冲突即停止扩展请求。若程序在数据库提交后、文件发布前中断，可从库内原文恢复清单。目录中没有对应数据库证据的文件不得自动导入。同步目录应单独设置，避免与手动审核区复用。

停用时无需定时器或额外进程。未编入同步支持时，原行情写者不会启动日历采集。编入后仍需单独打开运行开关。写入前后会复核维护任务的实例、租约和领取状态。同一交易日的归档由原调度器在下一自然日触发，次日休市不取消这次归档。
