# 运行与验收

## 运行边界

jkc-server 使用 Axum、Tokio 和 SQLx。开发兼容模式 combined 复用同一前台池，最多 8 个连接。隔离模式 identity、accounts 与 market 使用不同进程、不同数据库、不同角色，各最多 2 个连接，获取连接上限 3 秒。jkc-ingest 是单独进程，回放模式只面向隔离环境。服务不自动改表、不调度采集、不载入本地配置文件。禁用请求日志，错误不回显数据库地址。生产用反向代理终止 TLS，限制请求速率与请求体，数据库角色设定查询超时。开发和发布应使用各自的数据库。

|进程设置|含义|
|---|---|
|JKC_BIND|默认 127.0.0.1:8080，端口 0 可供临时测试|
|DATABASE_URL|由进程管理器提供，缺失时健康状态降级。私有 socket 配置可参考 ops/jkc-identity.service|
|JKC_ALLOWED_ORIGINS|默认为空缺。指定时用逗号分隔规范前端 Origin，禁止通配符、路径及尾斜杠，回环外必须 HTTPS|
|JKC_ALLOW_REGISTRATION|默认关闭。邮件和验证链路通过独立验收前保持关闭。仅隔离 debug 测试可用 local-test|
|JKC_SERVICE_MODE|默认构建为 combined，独立测试可指定 identity 或 market，完整账号特性另支持 accounts。裁剪构建只支持 identity|
|JKC_API_ORIGIN|仅 Pages 函数侧配置，当前只接受 https://api.jinkuaicha.com，缺失时 503。浏览器只请求同源 /api/v1，开发期由 Vite 代理到本机 8080|
|JKC_CLOSING_ENABLED、JKC_CLOSING_SHA256|可选公开收盘后备。仅审核过同源快照及其摘要后才可启用|

示例为仅本机可达的开发库，需提前创建同名无特权测试角色。请勿将生产连接串存入仓库。

```sh
export JKC_BIND=127.0.0.1:8080
export JKC_ALLOWED_ORIGINS=http://127.0.0.1:5173
export DATABASE_URL=postgresql://postgres@127.0.0.1:55432/jkc_server?sslmode=disable
cargo run --locked -p jkc-server
```

GET /healthz 只表示进程运行。GET /readyz 在两秒内按模式检查数据库连通性与必需表，隔离模式另查运行权限，成功 200，否则 503。GET /api/v1/health 为兼容接口，HTTP 200 仍须验 JSON、code=0、data.status=ok 和 data.database=ok。探针无法证明数据完整、模式版本、身份访问权限或行情新鲜度。Redis 暂未接入。只开放身份的场景由代理按精确路径白名单分流，行情继续走原服务。

## 私有库与迁移

1. 新建独立 PostgreSQL 14 兼容库。限制访问到应用所在机器或专用内网，运行与迁移角色分开，收回 PUBLIC 的连接及建表权限。可用本机 socket 和 peer 认证，跨主机需配置 sslmode=verify-full 并校验服务端证书。核实恢复点、角色与回退环境后再变更。
2. 用迁移角色通过受控客户端连接目标，核对 current_database() 和 current_user。仅对空白隔离库执行以下 psql 指令。完整身份功能依次使用前三个文件，行情联调再执行第四个文件。只读汇总目标仅需 0001。行情脚本是测试基线，不支持直接覆盖存量表。
```sql
\set ON_ERROR_STOP on
BEGIN;
\i crates/identity/migrations/0001_identity.sql
\i crates/identity/migrations/0002_management.sql
\i crates/identity/migrations/0003_sync_mail.sql
\i crates/market/schema.sql
COMMIT;
```
3. 只授予运行角色所需 schema USAGE 及业务表读写权限。行情只读，禁止应用运行角色拥有 DDL 或迁移权限。以该角色执行空库检查、合成账号闭环及基金点查，确认权限与隔离。快照按批次刷新。
4. 身份迁移由 jkc-transfer 单独执行。JKC_TRANSFER_SOURCE 和 JKC_TRANSFER_TARGET 经受控环境注入，源为只读，目标使用短期专用角色，连接需通过证书校验。只获计数许可时仅能用带 inventory 的新版本执行 inventory，不传额外参数。该模式只做只读汇总。check 和 apply 均会接触明细并向目标事务写入，另需确认授权和 0003 的 source_revision 列权限。具备迁移授权后先 check 再对账，参数按用户数、已验证数、收藏数、收藏人数、设置数顺序传入。根据已获授权的阶段选择目标库，预迁与正式切换的条件见下。不要打印行或记录敏感参数。迁入后再次 check，验证禁用账号、重复迁移、角色、冲突与新旧读写差异。切换前保留旧库。开放写入后回退必须先冻结并核对增量，禁止直接用旧副本覆盖。
5. 发布操作、资源约束和回退见 [运维说明](../ops/README.md)。本仓不含部署授权。不要把测试数据库的本机信任认证复制到生产。

## 可复验构建

- Rust 1.101.0，cargo test --workspace --locked，cargo fmt -p jkc-server --check。隔离数据库测试采用各模块显式开关。Node 24，npm --prefix web ci 后执行 npm --prefix web run build。
- Windows MSVC 构建 Linux 时，使用隔离工具链添加 x86_64-unknown-linux-gnu，设置 CARGO_TARGET_DIR 及 JKC_ZIG 指向 Zig 0.14.1 可执行文件，运行 `./crates/server/tools/linux.ps1 -Component identity`，另分别指定 smoke、transfer 和 server，结果保存在 CARGO_TARGET_DIR 下 linux-artifacts 的同名子目录。server 含默认特性，用于单独配置 market 实例。Linux 原生可用 Ubuntu 22.04 x86_64 构建机执行 cargo build --release --locked -p jkc-server -p jkc-identity --bins。生产主机不编译。
- 对每个产物核对 sha256sum、readelf -h、readelf -d、readelf --version-info 和文件权限。禁止依赖高于 GLIBC_2.35 的符号。使用临时回环端口验证健康状态、未连接库的降级、信任来源预检和错误状态。发布前仍须在目标版本的隔离库上做完整迁移与恢复演练。
- Node 24 从工作区执行 node crates/server/tools/export.ts 新目录，依照 files.txt 逐一复制到不存在的外部目录。脚本不执行 Git，不跟随链接，发现漏项请先审核再追加。输出树摘要按路径顺序对文件名、零字节和文件 SHA-256 原始字节做 SHA-256。输出目录不包含旧前端、旧代理或旧服务，依赖旧实现的对照项目只在原工作区运行。


## 可选模块与版本变化

- 身份管理功能另需按顺序应用 0002_management.sql、核实角色变更与审计所需的最小权限。首版候选的授权不等于管理功能授权。受控迁入还支持专用只读来源和固定本机 peer 目标。仅限 Linux 预检过的 /run/jkc-identity、端口 55439、库 jkc_identity、迁入角色 jkc_migrate，细节见 [身份说明](../crates/identity/README.md)。迁移和服务运行角色严格分离。
- 公式和预警分别在迁移角色下应用 crates/formula/schema.sql 与 crates/operations/schema.sql。预警依赖同一库的身份表和行情物化视图。服务按当前会话确定所有者，每账号最多 100 项。GET/POST /api/v1/alerts、PUT /api/v1/alerts/{id}/toggle、DELETE /api/v1/alerts/{id}。条件为 and 或 or，1 至 8 条数值比较，字段为 price、close、nav、premium_rate、turnover_rate、change_pct、amount、volume。不接收自定义收件地址，未启用任何出站投递。
- 默认只存规则。JKC_ALERT_EVALUATION=1 开启每分钟一批 50 条的轮询，按上海当日收盘快照匹配，同一规则同一交易日只更新一次，跨基金命中时按代码取首项。没有实时推送、短信、邮件或历史回放。数据库异常时记录固定错误，既有记录不变。
- GET /api/v1/diagnostics 只公开依赖状态。/api/v1/admin 下 monitor、diagnose/db、diagnose/fund?code=、audit-log 须管理员，未接入的 redis、queue、fetcher 与 ops/cache-clear 返回 503。仅明确设置 JKC_ALLOW_MV_REFRESH=1 且角色具备相应权限时 POST ops/mv-refresh 可并发刷新固定 public.fund_snapshot，锁等待 1 秒、语句 10 秒。刷新状态记入审计。不要为了刷新给应用扩大角色权限。没有远程命令执行接口。
- 身份目录中放置可信 jkc-server 与 jkc-smoke，迁入目录只放可信 jkc-transfer。分别用 `bash crates/server/tools/verify-linux.sh <目录> identity` 和 `bash crates/server/tools/verify-linux.sh <目录> transfer` 检查架构、glibc、依赖、路径、回环探针和预检。临时仓库首次暂存后运行 node crates/server/tools/check-index.ts <输出的树摘要> 复核换行与索引内容。



## 两个迁移阶段

1. **隔离预迁快照**。本阶段只允许将已获授权的一致只读快照导入全新、空白、未开放业务读写的隔离目标。原来源继续提供业务，是唯一权威。迁移进程独立，按指定来源、列及期限限权，先核实目标为空、备份与恢复方案可用，再核对 inventory、check 及获准的 apply。不得把检查事务当作最终快照，实际导入另取单次一致快照。记录对账时间和汇总，不保留明细日志，完成后撤权，不开放新服务、不改路由。预迁数据随旧源写入而过时。
2. **正式切换**。需独立的切换授权。冻结旧源并排空写入，重新取得最新一致快照，使用另一个干净目标库按完整迁移链重建，不能把预迁库直接提升。校对身份、验证状态、自选、设置与增量水位，验证新库备份恢复、旧版本回滚及受限权限，再按批准的变更窗口切流。新写入发生后先停写和对账，再制定增量回迁方案。出现偏差则不切流。

0001 支持只读汇总和限定身份服务。管理与注销要求 0002。最新迁移工具的 check 和 apply 还需要 0003 提供的 legacy.source_revision 以及迁移角色对应列 SELECT。邮件验证和重置流程另依赖 0003 的 attempts、next_attempt。业务服务本身不得读取 legacy。QA 完整测试库用 0001、0002、0003，详见 [独立验收](../qa/README.md)。

## 独立部署与隔离验收

生产候选只绑定回环，既有 Nginx、公开域名和旧业务维持不变。每种模式独立进程、不同数据库、不同操作系统和 PostgreSQL 角色。禁用新增定时任务、自动发信、外部存储和物化视图刷新。

|模式|部署边界|就绪要求|
|---|---|---|
|identity|使用 cargo build --release --locked -j1 -p jkc-server --no-default-features。裁剪版即使未设模式也只能运行身份服务。拒绝非回环和开启注册、刷新或预警评估的配置|固定 peer 传输、0001 登录及本人数据所需列权限、无角色和状态写权、无 legacy 读取权限、无行情表且存在可用身份。空库保持未就绪|
|market|使用默认特性二进制，显式 JKC_SERVICE_MODE=market。仅限独立行情库，应用连接采用只读事务。不得使用身份、迁入、采集或物化视图所有者角色|必需公开关系可读，无用户表访问、无表写入或建表权限，快照含非未来且有收盘价的交易记录。不能据此断言时效合格|
|combined|旧测试兼容模式，完整测试库同时具有身份、行情结构。可选特性只在该模式挂载|检查两域核心表，完整功能仍须通过 QA|

身份候选配置如下，沿用受限 systemd 单元，禁止继承 PG 前缀环境变量。服务不在运行时执行迁移。

```ini
JKC_SERVICE_MODE=identity
JKC_BIND=127.0.0.1:18081
JKC_ALLOW_REGISTRATION=0
DATABASE_URL=postgresql://jkc_identity@localhost:55439/jkc_identity?host=/run/jkc-identity
```

Linux 发行版固定校验以上身份角色、库、目录和端口。非默认构建的调试验收允许临时回环连接。GET /healthz 是进程探针。GET /readyz 失败为 503，兼容 GET /api/v1/health 仍可返回 200，须同时检查 data.service、status 和 database。目录和套接字权限、peer 映射、跨库 CONNECT 拒绝及身份写入须另行实测。预迁快照禁止常驻应用接入，不要为了探针变绿而插入账号、扩大权限或开启注册。

资源从 2 个 Tokio 线程、每个隔离实例 2 个前台连接、4 秒 SQL 超时开始。先验证身份实例，内存和交换无回归后再单独试行情。只在隔离验收机运行 bash crates/server/tools/test-isolation.sh，须使用独立网络及挂载命名空间、可信 PostgreSQL 14 工具包和两个本机构建文件。脚本仅在 tmpfs 创建合成库。

回退由运维先停新实例、确认无新写入，再还原受信的上一版本及匹配配置，复核原接口与访问控制。预迁隔离库不接回旧服务，不授常驻账号访问。发生用户写入后必须先冻结和对账再回退。

迁入工具启动时必须自行禁用进程转储并读回内核状态。在实际受限执行单元中先无参数输入运行 `jkc-transfer protection-check`，仅退出码 0 且输出 process_dumpable=0 才能继续。此检查不替代禁用交换、受限文件权限和日志保护。禁止为此修改整机转储配置。

验收已封存库之外的独立空白实例时，使用隔离挂载和网络命名空间。独立进程根只包含新测试数据与专用 /run。PG14 在内部固定 socket 路径和端口运行，宿主原数据库、原 /run 和封存备份绝不可见。不得重启封存单元，禁止向宿主原路径建立任何映射。仅使用合成资料。


[独立合成验收单元](../ops/rc4-acceptance.md) 使用回环 18084 和私有 /run 的受限映射。只把单独建立的合成 socket 目录映入单元，按文档核实 inode。合成验收使用 `bash ops/check-rc4.sh live` 和 `bash ops/check-rc4.sh ready`，不要执行用于 18081 的常规脚本。

行情验收另用默认特性构建文件，必须显式设置 JKC_SERVICE_MODE=market，JKC_BIND 建议 127.0.0.1:18085，JKC_ALLOW_REGISTRATION=0。隔离合成 PG14 可在独立 peer 映射下设置 DATABASE_URL 为 `postgresql://jkc_market@localhost:55439/jkc_market?host=/run/jkc-rc4`。连接角色只能读 market-ready.sql 枚举的 11 个公开关系，不能读身份表或修改业务数据。仅在独立空间内运行。空库会返回 503。外部验收必须断言 data.service 等于 market、身份路由返回 404、公开合成基金分页及 POST /funds/query 正确。默认特性构建可运行 combined，不能省略模式配置。通过验证也不自动启用线上入口。


## 独立账号服务 accounts

此模式须另行编译与授权。不要替换受限身份发行物。Linux 从根执行 `cargo build --locked --release -j1 -p jkc-server --no-default-features --features accounts`。本模式不编译行情。Windows 交叉构建用 `./crates/server/tools/linux.ps1 -Component accounts`。缺省仍为受限 identity。独立回环示例采用另一个私有命名空间，内部目录仅映射新身份集群的 socket。

```ini
JKC_SERVICE_MODE=accounts
JKC_BIND=127.0.0.1:18086
JKC_ALLOW_REGISTRATION=0
DATABASE_URL=postgresql://jkc_accounts@localhost:55439/jkc_identity?host=/run/jkc-identity
```

新空库由独立所有者应用 0001、0002、0003。创建无继承、无成员关系、无建库、建角色、复制或绕过行安全权限的 jkc_accounts。撤销 PUBLIC 对 public 的 CREATE 和对数据库的默认 CONNECT，仅准许指定身份库、专用操作系统用户及 peer。按 [列授权](../crates/server/tools/accounts-grants.sql) 配置。登录角色不能替代该角色。注销要写 state、清空头像引用、撤销会话、写入关闭记录和仅追加审计，锁定会话行需要 UPDATE(expires_at)。禁止授予角色变更、审计读取、legacy、行情和迁入权限。注销返回 cleanup_pending，不承诺对象已物理删除。

- 账号角色默认不具备注册或邮件队列权限。邮件授权到位后，找回需追加 recovery 的 SELECT(digest,expires_at,requested_at)、INSERT(account_id)、UPDATE(requested_at,digest,expires_at,attempts,next_attempt)。注册验证另需 enrollment 的 SELECT(email,digest,expires_at,requested_at)、INSERT(email)、UPDATE(requested_at,digest,expires_at,attempts,next_attempt)、DELETE 以及 accounts 的 INSERT(id,email,password_hash,state)。禁止 INSERT(role)。邮件工人另用 jkc_mail，按 [身份说明](../crates/identity/README.md) 核验其授权。
- 启用找回与重置须显式 JKC_MAIL_QUEUE=enabled，注册和验证另须 JKC_ALLOW_REGISTRATION=1。独立监管进程仅在邮件工人通过授权及健康检查后更新 /run/jkc-status/mail-ready 空文件。目录及文件均为 root 所有，组与其他用户不可写，不能是软链接。凭据缺失或工人离线时停止更新并移除标志。标志超过 60 秒即失效。仅新申请 register 和 recover 要求标志新鲜。已发出的验证与重置仍需开关，但不依赖工人此刻在线。当前没有部署监管进程，默认保持关闭。未授权不发信。排队响应不保证实际投递。
- 头像须显式 JKC_PRIVATE_AVATARS=local-sdk，独立授权的本地适配器提供 /run/jkc-private/adapter.sock。未接通返回 503。禁止把邮件或对象存储授权塞给 HTTP 进程。就绪探针验证核心账号数据库，外部能力分别验收。
- 测试机上以 `cargo test --release --locked -j1 -p jkc-server --no-default-features --features accounts --test accounts --no-run` 编译 Linux 测试文件。用 `unshare --mount --net --propagation private bash crates/server/tools/test-isolation.sh <PG14归档> <受限身份ELF> <行情ELF> <账号测试ELF>` 执行。只限独立构建机，依赖 Linux、util-linux、iproute2、curl、tar、xz 与可信的内嵌 PG14 工具包。新账号路径在临时集群中单独创建 peer 角色并拒绝其他角色连接。结束后临时文件随命名空间消失。
