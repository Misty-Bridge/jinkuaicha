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
- 行情版还会在空白 PG14 上验证仅开放所需列的只读角色、Unix peer、无采集表和不完整日期索引。此项保留 1800 毫秒的单条语句时限。
- 本入口覆盖后端离线验证。浏览器、前端打包、历史备份恢复及上线前与目标系统的兼容检查单独执行。

## 干净环境依赖

| 用途 | 依赖 |
| --- | --- |
| 公共层及归档 CLI | CMake 3.22+、C++20 编译器（已用 GCC 11）、Ninja 或 Make、libpq 开发包、OpenSSL、nlohmann_json 3.10+ |
| HTTP | pkg-config、cpp-httplib（已用 0.26.0 和 zlib 压缩支持）。提供 `cpp-httplib.pc` 或 `httplib::httplib` 的 CMake 配置，库与头文件的编译选项须一致 |
| 全量构建 | hiredis、libcurl、Gumbo、libargon2、libcrypt、libpng、zlib 的开发文件。身份版需要 libcurl、libargon2、libcrypt，完整头像验证还须有 libpng |
| 离线测试 | Bash、GNU coreutils、util-linux（flock、runuser）、Python 3.10+ 标准库、PostgreSQL 14 服务端工具（initdb、postgres、pg_ctl）、psql、redis-server、系统时区数据 |

Ubuntu 22.04 可预装 `build-essential cmake ninja-build pkg-config libpq-dev libssl-dev nlohmann-json3-dev libhiredis-dev libgumbo-dev libcurl4-openssl-dev libargon2-dev libcrypt-dev libpng-dev zlib1g-dev python3 postgresql-14 postgresql-client-14 redis-server util-linux tzdata`。另按上表准备匹配版本的 cpp-httplib。环境中无需启用系统级数据库服务。使用非标准前缀时，通过 `CMAKE_PREFIX_PATH` 或 `PKG_CONFIG_PATH` 指定已安装库，通过 `JKC_PG14`、`JKC_REDIS_BIN` 指定各自的可执行文件目录，`psql` 需在 `PATH` 中。私有 Redis 库目录可用 `JKC_REDIS_LIB` 指定。

## 选择可执行文件

~~~bash
build="$(mktemp -d)"
cmake -S backend -B "$build" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DJKC_SERVER_PROFILE=market
cmake --build "$build" --target jkc_server --parallel 1
~~~

另可在上述行情版构建完成后运行 `python3 -I -B backend/tools/verify-market-read.py "$build/jkc_server" --history`。它会在独立临时 PG14 中构造约 267 万条合成历史行，重启临时库并启动新的行情进程后读取两板。运行前请保证非特权测试进程能执行该文件、临时目录有足够的可用空间，并按上文设置数据库和 Redis 工具路径。它不会清理操作系统缓存，也不会接触既有服务。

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

## 日线与报价的成交口径

- 独立日 K 的成交量或成交额可以缺失。来自报价的收盘价须有正的整手成交量。显式零手、停牌和已核实无成交的记录不计实价。负量额、无效数和收盘或开盘超出已给高低价区间的记录不用于行情、溢价、滚动均值或预警。
- 腾讯报价字段 35 提供价、手数和元级成交额，字段 37 以万元计。实测零金额与正量矛盾。旧的腾讯日线和报价可能只保留万元取整值。当成交量为正，且 `max(已给的成交价、开盘价、最高价) × (手数 + 1) × 100 < 10000 元`，才允许把该零值按缺额处理。判断使用四位小数价格，边界相等时拒绝。接口返回空金额，保留旧日线原值，不推算成交额。
- 同一代码的有效独立日线优先于受损报价。无效日线的已确认净值仍可读取，矛盾记录留待核查。归档预演和事务内写后复核使用相同口径。实价覆盖低于 95% 时不写行情。
- 整板在同一只读快照生成。有以交易日为首列的有效普通 B-tree 索引时，先取不晚于目标日的三个最近入库日期，筛选量价、净值及最近三笔合规成交，证据不足的代码再回查历史。无日期索引时按代码和交易日查找。两个入口保留停牌、零成交和晚到净值语义。仅在这一事务内关闭 JIT，沿用角色的查询时限。无需暖机、建表或提升权限。
- [JSON 判定](include/jkc/price_evidence.hpp) 与 [日线查询谓词](include/jkc/dated_trade.hpp) 分别处理批次和历史数据库。更改时同步更新 [按日切片](api/board.sql) 与 [按码查询](api/board_by_code.sql)，CMake 检查滚动窗口的谓词是否一致。边界回归见 [交易测试](tests/README.md)。

## 只读行情与采集接管

只读行情可以只用旧日线、名单和交易日历。没有通过核验的报价时，历史价保留自己的价格日。新交易日开盘仍无当日成交时，该项标为过期并撤下当前折溢价。图表与数据接口按已存交易日返回历史价格和折溢价。历史估算切片不能替代当前估算。交易所时间以数据库的北京时间为准。

启用采集增量需要同时满足以下条件。

1. 新写者已安装带 `legacy_log_id` 的单次接管表、任务和尝试回执表、报价与估算表。在旧表不齐的只读环境跳过视图安装。由结构所有者在已升级的隔离库执行 [发布视图](storage/market-release.sql)，再用 [授权脚本](storage/service-grants.sql) 的 `market` 或 `observer` 配置授予只读角色查询权限。该普通视图不复制历史数据。读端不需要采集原表、接管明细或旧日志访问权。旧角色已获得的原表授权须单独核对和收回。
2. 旧写者停止并排空，完成唯一接管登记。首次签收须在批准时限内，次日继续核验原登记与当日任务。可设置 `JKC_MARKET_CUTOVER_SHA256` 绑定已核准的接管摘要，必须是 64 位小写十六进制。格式错误时拒绝启动，值不匹配时不取新批。未设置时仍要求有效登记、写者世代、任务回执及时间关系。
3. 实时批次只接受已确认发布的完整或部分结果。估算需有独立的成功回执。任务与当次尝试必须一致，回执绑定接管摘要、写者世代、板块批号、当日时隙和实际发布数量。未登记、未回执、重试中、沿用旧结果和已过期的数据均不补作新价。时点与交易日不同的估算不作为实时依据。

页面列表、详情、批量与事件流共用交易时段边界。盘前、午休、复市、收盘、过期和跨日均可提前结束两秒复用窗口。查询或编码跨过硬截止时丢弃旧结果再读取。撤出采集后应停止旧进程并使用无增量读取权的角色重启，再核对日线日期、缓存和降级表现。部署程序不自动授予写权或启动采集。

### 日历与最后成交日

读端必须在同一数据库快照内确认今天、上一开市日及中间每个自然日。当天 09:30 前和明确休市期间按上一开市日展示；开市后旧成交按原价日标记过期，不沿用旧折溢价。缺日、缺基准或登记有冲突时，列表、详情、批量、事件流新连接和就绪检查返回 503。存活检查仍独立。按日期查存量行情是历史查询，不代表当前价。历史库没有年度登记时只能核对日期覆盖，不能仅凭开市日总数证明休市公告一致。

安装 [年历登记](calendar/schema.sql) 后，先由独立同步角色登记当年与所需上一年度，核实完整年度与已审核来源。只读角色需再次应用 [market 或 observer 授权](storage/service-grants.sql)，仅增加 `trade_year`、`version`、`manifest` 三列。它会校验登记版本、可用时间和两个来源的日序摘要，并逐日核对交易日历。读端无需原文、探测历史或写权限。原文验真由受控同步端与写者负责。只要存在登记表，缺登记或缺列权都不能退回旧路径。

完成迁移后设置 `JKC_MARKET_REQUIRE_CALENDAR=1`，防止登记表缺失时降为旧库检查。旧库兼容时可以省略该开关。对已确认有冲突的日历，先停止受影响读写并查明原因，不得通过撤掉登记绕过。回撤读端时先下线该进程，按授权记录单独回收新增列权；保留原始登记与历史日历。写者的独立权限另行管理。

## 写者与沪深交易日历

正式写者构建显式编入日历维护，使用干净目录和独立的数据库角色。示例只编译程序。

~~~bash
worker_build="$(mktemp -d)"
cmake -S backend -B "$worker_build" -DCMAKE_BUILD_TYPE=Release \
  -DJKC_SERVER_PROFILE=full -DJKC_IDENTITY=OFF -DJKC_INGEST=ON \
  -DJKC_CALENDAR_SYNC=ON -DBUILD_TESTING=OFF
cmake --build "$worker_build" --target jkc_worker jkc_calendar --parallel 1
~~~

- 写者为 `ingest/jkc_worker`，日历工具为 `ingest/exchange-calendar/jkc_calendar`。离线全量验收也会指定 `-DJKC_CALENDAR_SYNC=ON`，验证合成交易年度和缺少授权时的禁用状态。行情和身份分包不链接日历写入组件。
- 运行时默认关闭。启用需独立的 `JKC_CALENDAR_DATABASE_URL` 与 `JKC_CALENDAR_ROOT`，仅在完成授权后设置 `JKC_CALENDAR_SYNC_ENABLED=1`。日历角色和行情写者连接同一行情数据库，前者只能追加核验过的缺失交易日期及自身回执，后者不能写交易日历。沿用原维护时隙，不另启动周期进程。应先预置当前年度已核验历史，只有未来和当日的空缺能够自动补齐。
- [日历组件](calendar/README.md) 说明独立只读 CMake 目标、来源核对、受限同步、预演与回退。研究程序使用 `jkc::calendar_reader` 和 `<calendar_reader.hpp>`，不需要行情写者、网络、数据库或原站账号。数据版本与可用时间由调用者独立确认。当前交易日缺少证据时不得推断为开市。

### 正式日历和历史夹具的区别

启用 `JKC_INGEST` 构建写者时，必须同时启用 `JKC_CALENDAR_SYNC`。全新构建缺省启用日历校验，缓存中的显式关闭值会让配置失败。只需 HTTP 时可用 `-DJKC_INGEST=OFF`。数据库日历维护的写权限和运行开关仍然独立、默认关闭。

- 正式验收可以在上述全量离线入口内运行。若已有带 `BUILD_TESTING=ON`、`JKC_TEST_PRIVATE_SERVICES=ON` 的全量构建，可在同一离线环境执行 `ctest --test-dir build/full -L certified --output-on-failure`。测试直接调用正式的 `jkc_worker`、`jkc_archive`，并链接有年度守卫的同一采集库，检查两年度两源凭据、元旦次日归档时点、两日签收和不同角色的列权。仅测试驱动注入固定时钟，在本地临时库完成接管、拒绝异常提交并验证重放。测试中的交易日、行情和公告正文均为合成样本，不能用于实际交易。
- 既有 2024 年等历史用例缺少全年公告和新版回执。它们只在测试构建中使用 `jkc_ingest_fixtures` 和只读的 `jkc_worker_fixture`，不证明正式采集日历和接管逻辑。生产构建应指定 `-DBUILD_TESTING=OFF`，只交付所需的正式目标，不复制整个构建目录。
- 历史签收中的实价必须继续得到逐码保护。已签收的实价不能被新零证据替代，失实价的尝试保留失败记录。取得同日新实价后才能重新核验。历史零证据仍可由实价替代，不扩大旧写者留下的业务权限。

## 归档与故障恢复

`jkc_archive --day YYYY-MM-DD` 默认只读诊断，`--batch-file` 可附带已核准的当日证据。写入要求 `--apply` 和与预演相符的 `--expect` 摘要及数据库日期授权。调度进程在同一数据库事务内校验租约和尝试编号、更新逐码结果并写入回执。此前的失败记录保留。按日期和证据重放时，真实成交与明确停牌受保护，缺失证据保持待补。不要让旧写者与新写者同时负责同一业务日。

进一步查阅 [构建入口](CMakeLists.txt)、[HTTP 角色选择](src/main.cpp)、[归档 API](include/jkc/archive.hpp)、[离线测试注册](tests/CMakeLists.txt)。
