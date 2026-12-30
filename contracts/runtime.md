# C++20 运行与兼容

根目录 CMake 默认只读行情。`backend/` 仍可独立配置，默认 full。每种配置使用新构建目录，以免旧 CMake 缓存带入无需的角色或关闭校验。[依赖、命令与离线测试](../backend/README.md)和[按角色打包](../ops/README.md)与下表配合使用。实际业务逻辑、调度、数据库事务和原生探针均由 C++ 实现。构建和隔离验收另用 Shell、Python 和 Node.js。

## HTTP 进程

|编译配置|运行角色 `JKC_ROLE`|连接和责任|
|---|---|---|
|market|market|仅 `JKC_DATABASE_URL`，行情库只读。独立镜像不提供账户 API|
|identity|identity|仅 `JKC_IDENTITY_DATABASE_URL`，独立身份库。无行情读取权限|
|full|market 或 identity|按上述对应角色取连接。省略角色时为 market|
|full|combined|行情和身份两库。额外提供 `JKC_MODULES_DATABASE_URL` 时才挂载模块|
|full|modules|三库三角色。行情只读，身份库仅核验会话，模块库承载公式、规则和审计。不开公开行情与账号路由|

`JKC_SERVER_PROFILE` 只用于 CMake。`JKC_ROLE` 在启动时选择能力，不能扩大精简构建的路由。`modules` 提取自 full，必须显式传入正确角色。仅填写打包目录内的 ROLE 文件不会选择运行角色。多库模式检查数据库名和角色各不重复。不要共用超级用户或授权角色。

所有 HTTP 实例监听 `127.0.0.1`。`JKC_PORT` 默认 18088，取值 1024 至 65535，同机每个实例使用不同端口。`JKC_THREADS` 默认 4，范围 2 至 16。`JKC_DB_POOL` 默认 4，范围 1 至 16。`JKC_IDENTITY_POOL` 与 `JKC_MODULES_POOL` 各默认 2，范围 1 至 8。按可用连接和内存核定所有实例的总预算。用私有的服务环境或本机受限套接字提供连接，不能放入网页、源码、命令记录或构建产物。[浏览器边界](origin.md)另行配置。

## 数据与授权边界

- 新空行情库的结构见 [schema.sql](../backend/storage/schema.sql)、[archive.sql](../backend/storage/archive.sql)、[采集表](../backend/ingest/schema.sql)、[任务表](../backend/ingest/worker.sql)和[签收视图](../backend/storage/market-release.sql)。先核同名对象、分区、类型和已有索引。已有库不执行空库初始化脚本，不以 IF NOT EXISTS 代替结构核对。读角色按[服务授权](../backend/storage/service-grants.sql)独立建立。给写者的授权不能用于读端。
- 旧库缺少签收视图时只展示可验证的日线。新报价和估值只读通过接管、任务尝试和时序校验的公开批。`JKC_MARKET_CUTOVER_SHA256` 可约束接管摘要。启用日历登记后使用 `JKC_MARKET_REQUIRE_CALENDAR=1`，不得为消除失败撤掉登记。名单、价格与交易日未齐时不能以存活检查代替行情就绪。
- 身份库使用[分阶段授权](../backend/deploy/identity/README.md)。`JKC_IDENTITY_MAIL`、`JKC_IDENTITY_SIGNUP`、`JKC_IDENTITY_AVATARS` 和 `JKC_IDENTITY_ADMIN_WRITE` 分别控制邮件能力、注册、头像和管理写。注册与找回另需近期邮件健康证据，头像另需图像依赖。只启用已验收的功能。登录、改密、注销和资料等路由按服务授权与入口白名单开放。
- 模块库见 [modules.sql](../backend/storage/modules.sql)。`JKC_ALERT_EVALUATION` 控制规则评估，事件仅存库，未开放通知外发。`JKC_ADMIN_CACHE_CLEAR`、`JKC_ADMIN_MV_REFRESH` 默认关闭。物化视图刷新另需 `JKC_MAINTENANCE_DATABASE_URL`，在同一行情库使用不同的非超级用户。Redis 诊断只用本机 `JKC_REDIS_SOCKET`，不做通用命令执行。模块实例清缓存不表示其他进程已失效。

## 采集、日历与归档

正式构建写者显式使用 `-DJKC_INGEST=ON -DJKC_CALENDAR_SYNC=ON` 并关闭测试。历史年份夹具只属于测试构建。独立 [jkc_calendar](../backend/calendar/README.md) 的资料验证、预演、补缺与日常同步分开；仅构建日历并不启用写入。同步使用独立的 `JKC_CALENDAR_DATABASE_URL`、`JKC_CALENDAR_ROOT`，受 `JKC_CALENDAR_SYNC_ENABLED` 限制，不能覆盖冲突日期。

1. 先核业务日、交易日历、分区、应派时隙、既有旧账和新账。`jkc_worker --preflight DAY`、`--plan DAY`、`--status DAY` 与 `--takeover-plan DAY` 各有用途。预检和计划不授予接管。历史日或跨年归档须核实对应自然日与期限。
2. 停止并排空旧端，在有效窗口内校验停机证据、计划、旧任务终态和清单摘要。旧端已完成的等价工作保留原归属。证据冲突、过期、在途、无凭证的时隙不得默认重领。先完成经授权的接管预演和核准，再考虑启用。不得把空表、空队列或 takeover 预演当作写者就绪。
3. `jkc_worker --run` 需 `JKC_INGEST_ENABLED=1`、准确的 `JKC_INGEST_TAKEOVER_SHA256`、日历和授权。市场采集与归档使用不同权限和独立开关。未获归档授权时保持 `JKC_INGEST_ARCHIVE_ENABLED` 关闭。租约、尝试号和业务提交在数据库校验。任务表是恢复依据，禁止并行增加另一套写入任务。
4. `jkc_archive --day YYYY-MM-DD` 默认只读。退出 0 的预演仍然没有提交。写入要求相同证据与核准指纹、单日授权和原写者互斥。实价至少覆盖 95% 才能按规则落部分结果。零成交需独立逐码证据，不能充作实价或停牌。非完成回执的退出码 3 仍可能对应部分提交。中断时先查批号和修订，禁止盲目换批重跑或覆盖历史失败。

## 账号迁移和回退

预迁只能向封闭的空目标导入已授权的一致快照，旧端保持唯一权威，不能让新服务发布预迁数据。正式切换前须冻结旧源，重新核对完整范围、收藏归属及时间、未迁功能和差异。重做最新一致快照，按 `jkc_identity_import --check`、受控 apply、复核、seal 的顺序推进。写操作要求预期摘要和代次。仅用人数一致、导出成功或就绪 200 无法证明所有资料都已迁入。未能复核的对象先停止切换。

邮件投递由独立 `jkc_mail` 进程负责。`--once` 和 `--serve` 都可能实际投递，只能在已验证的站点、额度、权限和目标系统中使用。`JKC_MAIL_PUBLIC_ORIGIN` 使用受信任的 HTTPS 来源，另需明确开启 SMTP 投递和独占额度。测试只走隔离夹具。

切换前先在完全独立的空库做备份还原和双向核账。只读服务可恢复已核旧版本与原映射。若新端已有业务写入，先冻结、核对两侧数据与任务、制定增量回放或补偿，再决定单一写者。禁止用旧备份覆盖新成交或新用户资料。

## 历史候选保留范围

|保留内容|当前用途与差异|
|---|---|
|`Cargo.toml`、`Cargo.lock`、`crates/`|历史候选和数据格式对照。三个身份迁移 SQL 仍供合成恢复测试使用|
|`crates/server/tools/`、旧版 `ops/` 脚本和 `ops/smoke/`|只重建对应历史版本。旧健康响应、进程参数、身份角色及代理配置不能直接用于 C++|
|`qa/`|Pages 测试仍按 [当前入口](../README.md)执行。其他旧链路测试及演练保留，不等于已验收新服务|
|独立旧业务服务|实际切换前继续原单写职责，保留可恢复版本。仓库存在候选不能证明已经部署|

旧 Rust 的 once、timed、serve、peer、批导入与时隙恢复选项没有可以照抄的生产参数；新接管、受审证据、账号迁入和独立投递均需按新协议验收。保留[旧运行手册](https://github.com/Misty-Bridge/jinkuaicha/blob/526dc04b70307d70d943a310678be6ede90f94ae/contracts/runtime.md)供离线对账。
