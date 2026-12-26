# 运行与验收

## 运行边界

jkc-server 使用 Axum、Tokio 和 SQLx。identity 与 market 通过完整路径路由合并，复用同一前台池，最多 8 个连接，获取连接上限 3 秒。jkc-ingest 是单独进程，回放模式只面向隔离环境。服务不自动改表、不调度采集、不载入本地配置文件。禁用请求日志，错误不回显数据库地址。生产用反向代理终止 TLS，限制请求速率与请求体，数据库角色设定查询超时。开发和发布应使用各自的数据库。

|进程设置|含义|
|---|---|
|JKC_BIND|默认 127.0.0.1:8080，端口 0 可供临时测试|
|DATABASE_URL|由进程管理器提供，缺失时健康状态降级。私有 socket 配置可参考 ops/jkc-identity.service|
|JKC_ALLOWED_ORIGINS|默认为空缺。指定时用逗号分隔规范前端 Origin，禁止通配符、路径及尾斜杠，回环外必须 HTTPS|
|JKC_ALLOW_REGISTRATION|默认关闭。邮件和验证链路通过独立验收前保持关闭。仅隔离 debug 测试可用 local-test|
|JKC_WEB_API_ORIGIN|网页构建期可设受信独立 HTTPS API，留空为同源，详见 web/vite.config.ts|

示例为仅本机可达的开发库，需提前创建同名无特权测试角色。请勿将生产连接串存入仓库。

```sh
export JKC_BIND=127.0.0.1:8080
export JKC_ALLOWED_ORIGINS=http://127.0.0.1:5173
export DATABASE_URL=postgresql://postgres@127.0.0.1:55432/jkc_server?sslmode=disable
cargo run --locked -p jkc-server
```

GET /healthz 只表示进程运行。GET /readyz 对数据库做两秒限时 SELECT 1，成功 200，否则 503。GET /api/v1/health 为兼容接口，HTTP 200 仍须验 JSON、code=0、data.status=ok 和 data.database=ok。探针无法证明数据完整、模式版本、身份访问权限或行情新鲜度。Redis 暂未接入。只开放身份的场景由代理按精确路径白名单分流，行情继续走原服务。

## 私有库与迁移

1. 新建独立 PostgreSQL 14 兼容库。限制访问到应用所在机器或专用内网，运行与迁移角色分开，收回 PUBLIC 的连接及建表权限。可用本机 socket 和 peer 认证，跨主机需校验服务端证书。核实恢复点、角色与回退环境后再变更。
2. 用迁移角色通过受控客户端连接目标，核对 current_database() 和 current_user。仅对空白隔离库执行以下 psql 指令。新库全量联调用两个文件，身份单独试运行只执行第一个。行情脚本是测试基线，不支持直接覆盖存量表。
```sql
\set ON_ERROR_STOP on
BEGIN;
\i crates/identity/migrations/0001_identity.sql
\i crates/market/schema.sql
COMMIT;
```
3. 只授予运行角色所需 schema USAGE 及业务表读写权限。行情只读，禁止应用运行角色拥有 DDL 或迁移权限。以该角色执行空库检查、合成账号闭环及基金点查，确认权限与隔离。快照按批次刷新。
4. 身份迁移由 jkc-transfer 单独执行。JKC_TRANSFER_SOURCE 和 JKC_TRANSFER_TARGET 经受控环境注入，源为只读，目标使用短期专用角色，连接需通过证书校验。先 check 再对账，参数按用户数、已验证数、收藏数、收藏人数、设置数顺序传入。仅获批且冻结写入并独立备份后才可 apply。不要打印行或记录敏感参数。迁入后再次 check，验证禁用账号、重复迁移、角色、冲突与新旧读写差异。切换前保留旧库。开放写入后回退必须先冻结并核对增量，禁止直接用旧副本覆盖。
5. 发布操作、资源约束和回退见 [运维说明](../ops/README.md)。本仓不含部署授权。不要把测试数据库的本机信任认证复制到生产。

## 可复验构建

- Rust 1.101.0，cargo test --workspace --locked，cargo fmt -p jkc-server --check。隔离数据库测试采用各模块显式开关。Node 24，npm --prefix web ci 后执行 npm --prefix web run build。
- Windows MSVC 构建 Linux 时，使用隔离工具链添加 x86_64-unknown-linux-gnu，设置 CARGO_TARGET_DIR 及 JKC_ZIG 指向 Zig 0.14.1 可执行文件，运行 crates/server/tools/linux.ps1。Linux 原生可用 Ubuntu 22.04 x86_64 构建机执行 cargo build --release --locked -p jkc-server -p jkc-identity --bins。生产主机不编译。
- 对每个产物核对 sha256sum、readelf -h、readelf -d、readelf --version-info 和文件权限。禁止依赖高于 GLIBC_2.35 的符号。使用临时回环端口验证健康状态、未连接库的降级、信任来源预检和错误状态。发布前仍须在目标版本的隔离库上做完整迁移与恢复演练。
- Node 24 从工作区执行 node crates/server/tools/export.ts 新目录，依照 files.txt 逐一复制到不存在的外部目录。脚本不执行 Git，不跟随链接，发现漏项请先审核再追加。输出树摘要按路径顺序对文件名、零字节和文件 SHA-256 原始字节做 SHA-256。输出目录不包含旧前端、旧代理或旧服务，依赖旧实现的对照项目只在原工作区运行。


## 可选模块与版本变化

- 身份管理功能另需按顺序应用 0002_management.sql、核实角色变更与审计所需的最小权限。首版候选的授权不等于管理功能授权。受控迁入还支持专用只读来源和固定本机 peer 目标。仅限 Linux 预检过的 /run/jkc-identity、端口 55439、库 jkc_identity、迁入角色 jkc_migrate，细节见 [身份说明](../crates/identity/README.md)。迁移和服务运行角色严格分离。
- 公式和预警分别在迁移角色下应用 crates/formula/schema.sql 与 crates/operations/schema.sql。预警依赖同一库的身份表和行情物化视图。服务按当前会话确定所有者，每账号最多 100 项。GET/POST /api/v1/alerts、PUT /api/v1/alerts/{id}/toggle、DELETE /api/v1/alerts/{id}。条件为 and 或 or，1 至 8 条数值比较，字段为 price、close、nav、premium_rate、turnover_rate、change_pct、amount、volume。不接收自定义收件地址，未启用任何出站投递。
- 默认只存规则。JKC_ALERT_EVALUATION=1 开启每分钟一批 50 条的轮询，按上海当日收盘快照匹配，同一规则同一交易日只更新一次，跨基金命中时按代码取首项。没有实时推送、短信、邮件或历史回放。数据库异常时记录固定错误，既有记录不变。
- GET /api/v1/diagnostics 只公开依赖状态。/api/v1/admin 下 monitor、diagnose/db、diagnose/fund?code=、audit-log 须管理员，未接入的 redis、queue、fetcher 与 ops/cache-clear 返回 503。仅明确设置 JKC_ALLOW_MV_REFRESH=1 且角色具备相应权限时 POST ops/mv-refresh 可并发刷新固定 public.fund_snapshot，锁等待 1 秒、语句 10 秒。刷新状态记入审计。不要为了刷新给应用扩大角色权限。没有远程命令执行接口。
- 放在独立 Linux 目录的两个可信文件可用 bash crates/server/tools/verify-linux.sh <目录> 检查架构、glibc、依赖、路径、回环探针和预检。临时仓库首次暂存后运行 node crates/server/tools/check-index.ts <输出的树摘要> 复核换行与索引内容。
