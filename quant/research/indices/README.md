# 指数输入、时钟和历史复核

本模块负责指数、汇率、交易日和可见性。程序不采集基金净值或持仓，不连接业务数据库。日级命令在 [daily](daily/README.md)，科研程序在 [reproduction](reproduction/README.md)，对外提交不包含原始行情、成分表、授权、年历原文、签收记录、结果或模型。

## 断网验证

从仓库根目录执行。使用 Linux、CMake 3.22 以上、C++20、libcurl、OpenSSL、PostgreSQL 开发头和 nlohmann/json 3.10 以上。Python 3.10 以上可选，科研合成测试只用标准库。预先装好依赖，构建和下列测试均离线。首个命令建立全新的临时构建树。完整日级程序需要同仓 `backend/calendar/calendar_reader.hpp`，跨目录可指定 `-DML04_CALENDAR_DIR` 与 `-DJKC_BACKEND_DIR`。

```sh
set -eu
B=$(mktemp -d)
I="$PWD/research/indices"
test -f backend/calendar/calendar_reader.hpp
cmake -S "$I/daily" -B "$B/daily" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B/daily" -j2
test -x "$B/daily/index-daily"
ctest --test-dir "$B/daily" --output-on-failure
cmake -S "$I/reproduction" -B "$B/history" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B/history" -j2
ctest --test-dir "$B/history" --output-on-failure
cmake -S "$I/reproduction/availability" -B "$B/check" -DCMAKE_BUILD_TYPE=Release
cmake --build "$B/check" -j2
ctest --test-dir "$B/check" --output-on-failure
```

独立的最小研究检查只编译窗口选择，仍需 CMake、C++20、libcurl 与 nlohmann/json，省去同仓其他模块和真实行情。

```sh
V=$(mktemp -d)
cmake -S research/indices/reproduction -B "$V" -DINDEX_TICKS=OFF
cmake --build "$V" --target window -j2
ctest --test-dir "$V" --output-on-failure
```

生产构建不会编译历史采集器、复现脚本或行业字典。只有经过许可的投递才能进入日级服务，未审批的年历、失效输入和撤销记录均应显式拒绝。研究运行使用另一套父文件摘要记录，不能作为生产授权。合成控制只在自动清理的测试目录生成。

[历史研究方法与引用](reproduction/METHODS.md) 说明训练窗筛选、时区和缺失规则。[材料和许可范围](RIGHTS.md) 列出相应用途。若取得经允许使用的本地资料及独立核验摘要，可按[离线复核说明](reproduction/REPLAY.md)复验归档。重新构建会使用真实的当前验收时刻，新二进制和记录的身份需重新核对。
