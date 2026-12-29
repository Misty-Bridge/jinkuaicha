# 金快查 C++ 后端

金快查（JinKuaicha）的 C++20 服务提供 LOF / ETF 行情、自选与账户、公式、预警和受限运维接口。行情采集与归档由独立进程处理，PostgreSQL 14 保存任务状态和回执。下文的 shell 命令均从仓库根目录运行，使用 Linux 或 WSL。

## 一条命令离线验收

预装本节列出的依赖后运行

~~~bash
bash backend/tools/verify-offline.sh
~~~

[验证脚本](tools/verify-offline.sh) 在临时目录依次全新编译 `full`、`market`、`identity`。每组只运行该构建支持的 CTest 用例，包含非法角色拒绝、最小列权限、数据库隔离及实际回环 HTTP 请求。全量版另跑采集与归档合成流程，带身份的版本再跑独立账户流程和迁入检查。任一环节失败会停止并返回非零码。成功时每组各输出一行 `Verified`。

- 可在命令末尾追加 `full`、`market` 或 `identity` 单独复现。默认单任务编译，`JKC_BUILD_JOBS` 可设为 1 至 4。测试串行使用同一份检出目录的运行锁。
- 测试以合成记录新建临时数据库，PostgreSQL 和 Redis 仅用临时 Unix 套接字，HTTP 仅在本机回环。无需提供账户、业务数据库地址或上游配置。脚本清除继承的业务连接变量，不安装依赖，不部署。需要操作系统层的断网保证时，在仅启用回环的隔离环境中执行。
- 建议以非特权用户运行。临时目录与构建盘须可执行，系统需要可用的 `/tmp` 和回环设备。以 root 执行时，临时数据库会降权至 `nobody`。请确保该用户能访问相关可执行文件及其父目录。
- 本入口覆盖后端离线验证。浏览器、前端打包、历史备份恢复及上线前与目标系统的兼容检查单独执行。

## 干净环境依赖

| 用途 | 依赖 |
| --- | --- |
| 公共层及归档 CLI | CMake 3.22+、C++20 编译器（已用 GCC 11）、Ninja 或 Make、libpq 开发包、OpenSSL、nlohmann_json 3.10+ |
| HTTP | pkg-config、cpp-httplib（已用 0.26.0 和 zlib 压缩支持）。提供 `cpp-httplib.pc` 或 `httplib::httplib` 的 CMake 配置，库与头文件的编译选项须一致 |
| 全量构建 | hiredis、libcurl、libargon2、libcrypt、libpng、zlib 的开发文件。身份版需要 libcurl、libargon2、libcrypt，完整头像验证还须有 libpng |
| 离线测试 | Bash、GNU coreutils、util-linux（flock、runuser）、Python 3.10+ 标准库、PostgreSQL 14 服务端工具（initdb、postgres、pg_ctl）、psql、redis-server、系统时区数据 |

Ubuntu 22.04 可预装 `build-essential cmake ninja-build pkg-config libpq-dev libssl-dev nlohmann-json3-dev libhiredis-dev libcurl4-openssl-dev libargon2-dev libcrypt-dev libpng-dev zlib1g-dev python3 postgresql-14 postgresql-client-14 redis-server util-linux tzdata`。另按上表准备匹配版本的 cpp-httplib。环境中无需启用系统级数据库服务。使用非标准前缀时，通过 `CMAKE_PREFIX_PATH` 或 `PKG_CONFIG_PATH` 指定已安装库，通过 `JKC_PG14`、`JKC_REDIS_BIN` 指定各自的可执行文件目录，`psql` 需在 `PATH` 中。私有 Redis 库目录可用 `JKC_REDIS_LIB` 指定。

## 选择可执行文件

~~~bash
build="$(mktemp -d)"
cmake -S backend -B "$build" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DJKC_SERVER_PROFILE=market
cmake --build "$build" --target jkc_server --parallel 1
~~~

编译身份版时在新的构建目录改用 `-DJKC_SERVER_PROFILE=identity`。默认 `full` 可生成完整 HTTP 服务、`jkc_archive`、`jkc_worker`、`jkc_identity_import` 与 `jkc_mail`。只需归档工具时使用

~~~bash
archive_build="$(mktemp -d)"
cmake -S backend -B "$archive_build" -DJKC_ARCHIVE_ONLY=ON -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$archive_build" --target jkc_archive --parallel 1
~~~

| 编译选择 | 允许的 `JKC_ROLE` | 所需连接 |
| --- | --- | --- |
| `market` | 仅 `market` | 行情只读 `JKC_DATABASE_URL` |
| `identity` | 仅 `identity` | 身份 `JKC_IDENTITY_DATABASE_URL`，独立启动，无需行情库 |
| `full` | 默认 `market`，也可 `identity`、`combined`、`modules` | 前两者按上表。`combined` 需要行情与身份，显式配置 `JKC_MODULES_DATABASE_URL` 才挂载额外模块。`modules` 需要三库，身份仅核验会话 |

`jkc_server` 仅读取所选角色需要的连接。多库模式逐对校验库名和数据库角色，禁止同名复用。服务绑定 `127.0.0.1`，`JKC_PORT` 默认 18088，多实例必须指定不同空闲端口。`JKC_THREADS` 默认 4，`JKC_DB_POOL`、`JKC_IDENTITY_POOL`、`JKC_MODULES_POOL` 分别默认 4、2、2。数据库连接由运行环境注入，不要把连接串写入代码、命令记录或构建产物。先检查 `/healthz` 存活，再检查 `/readyz` 或 `/api/v1/health` 的状态码与 JSON。行情缺少必需数据或身份迁入尚未封存时，就绪检查返回 503。

浏览器送出 `Origin` 时，须在服务端显式设置 `JKC_PUBLIC_ORIGINS`，例如 `https://www.example.invalid,https://example.invalid`。仅允许至多八个互不重复的小写 HTTPS 域名，不带路径、端口或空格。未配置时只接受无 `Origin` 的请求。经同源代理转发的浏览器写请求也可能携带 `Origin`。要原样转发并正确配置允许列表。无效配置会阻止启动。

## 数据库与授权

- 行情新空库依次参考 [基础表](storage/schema.sql)、[采集表](ingest/schema.sql)、[任务表](ingest/worker.sql)、[归档表](storage/archive.sql)。首次装表不会导入行情。请勿直接在已有库上重放空库脚本。采集角色独立使用 [worker 授权](ingest/worker-grants.sql)，初期仅采集而不接管归档可使用 [限制写入范围的授权](ingest/worker-market-grants.sql)。
- 身份使用独立库的 [身份表](identity/schema.sql) 与 [分角色授权](identity/grants.sql)。注册、邮件、头像和管理写操作默认关闭。独立发信程序还需显式指定链接使用的 HTTPS 站点 `JKC_MAIL_PUBLIC_ORIGIN`，并确保站点在 HTTP 服务允许列表中。在回环测试中只构造模拟邮件。不要为了使就绪检查通过而手工解除迁入隔离。
- 公式与预警使用第三个库的 [模块表](storage/modules.sql)。[服务最小授权模板](storage/service-grants.sql) 使用 psql 变量 `target_role` 和 `profile`。行情只读用 `market`，受限诊断用 `observer`，独立模块核验会话用 `verifier`，规则读写用 `rules`，启用评估须授予 `evaluate` 对应权限。模板仅向既有独立角色追加指定权限，须另查角色继承、PUBLIC 与已有授权。
- 默认不开预警评估、缓存清除或物化视图刷新。评估需 `JKC_ALERT_EVALUATION=1`，本地事件记录与对外通知分开。受限维护还需管理员权限及独立开关。PostgreSQL 14 并发刷新物化视图所需的 TEMP 权限仅考虑授予独立维护角色。服务不会自动运行采集任务，数据库结构由有权的维护者单独准备。

## 归档与故障恢复

`jkc_archive --day YYYY-MM-DD` 默认只读诊断，`--batch-file` 可附带已核准的当日证据。写入要求 `--apply` 和与预演相符的 `--expect` 摘要及数据库日期授权。调度进程在同一数据库事务内校验租约和尝试编号、更新逐码结果并写入回执。此前的失败记录保留。按日期和证据重放时，真实成交与明确停牌受保护，缺失证据保持待补。不要让旧写者与新写者同时负责同一业务日。

进一步查阅 [构建入口](CMakeLists.txt)、[HTTP 角色选择](src/main.cpp)、[归档 API](include/jkc/archive.hpp)、[离线测试注册](tests/CMakeLists.txt)。
