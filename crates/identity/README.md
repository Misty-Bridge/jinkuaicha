# 金快查用户中心

Axum 0.8 + sqlx/PostgreSQL。仅在隔离环境按序手动应用 migrations/0001_identity.sql 和 migrations/0002_management.sql，服务不会自行建库。无库返回 503。所有登录态采用显式 Bearer、随机 256 位不透明凭证、服务端仅存摘要、24 小时有效。客户端只在内存持有，页面重载后重新登录。GET /api/v1/auth/me 可恢复仍持有凭证的会话。所有响应禁止缓存。禁止记录 Authorization、请求体、令牌、SQL 参数和错误上下文。

## 仅核对汇总

若授权仅限汇总，唯一允许的工具入口是 jkc-transfer inventory。无其他参数，独立核对版本与校验值后方可由授权运维侧执行。使用下文对应连接方式，目标仅需 CONNECT、schema USAGE 和四表各一列 SELECT（accounts.id、legacy.account_id、watchlist.account_id、settings.account_id），无需 INSERT 或凭据列权限。源只执行固定计数 SQL，返回 users、verified、profiles、favorites、owners、settings、mfa。目标以 READ ONLY 事务仅计数 users、legacy、favorites、settings。汇总接口仅解析单行非明细结构，最大 1 KiB。不会自动触发后续步骤。check 和 apply 不能用于仅汇总场景。

## 01 受控迁入流程

仅授权运行方在受控服务器执行，禁止在个人设备复制生产数据。工具为独立二进制，Web 进程无需源库权限。默认无任何自动迁入。用 cargo build --release -p jkc-identity --bin jkc-transfer 构建，二进制接受无参数的 inventory，或者 check 或 apply 和五个独立复核的非负汇总数。其他参数拒绝运行。

1. 核实授权、维护窗口、旧库只读快照和回切路径。先在新的独立目标库建表，关闭注册及用户写入。用单独只读身份限权访问 auth.users、auth.mfa_factors、public.profiles、public.fund_favorites、public.user_settings。目标迁移身份仅需下述域表权限和事务级咨询锁，应用身份不应修改 legacy。不得启用语句参数、慢查询参数、请求正文、调试转储或进程环境日志。
2. 仅由运行平台向短生命周期进程注入 JKC_TRANSFER_SOURCE 和 JKC_TRANSFER_TARGET，直接连接远程数据库时两端强制 TLS verify-full，指定匹配主机及可信 CA。禁止在命令行、文件、报告、聊天中填写连接串。不得使用线上源库做开发联调。预先按顺序独立确认用户数、已验证数、收藏行数、收藏账号数、设置行数。核对 MFA 为零、无已删除与孤立账号、邮箱和 UUID 唯一，确认旧 Auth 与 profile 的封禁及角色来源。单独确认 backend-v2.user_watchlist 是否有记录，有记录则先按 UUID 合并到 LegacyUser.user_watchlist 再批量插入，目前 CLI 仅读 Supabase，不能假设另一来源为空。
3. 先运行 jkc-transfer check USERS VERIFIED FAVORITES OWNERS SETTINGS（用当次独立汇总数字替换参数）。直连源为可重复读只读事务，管理 API 为单条只读 SQL。目标在单个事务演练后回滚。核对来源数量、profiles 覆盖、收藏归属和设置、MFA、凭据格式、冲突。源角色保存在 legacy.source_role，权限默认 user，受信管理侧核准后单独调用 set_access，保留封禁值。未验证账号只保留 pending，密码不可登录。已验证且未封禁者可延用原密码，bcrypt 核验后在签发首个会话的同一事务升级为 Argon2id，失败不改凭据。旧密码超过 bcrypt 的 72 字节限制时走核验恢复。旧会话永不迁入。
4. 仅在已获独立切换授权、确认旧源冻结且演练一致后，运行同参数 apply。中断或结果不明先 check，切勿强制覆盖。相同 UUID、来源快照、邮箱、验证标记重复导入会跳过，不写回旧密码。源密码变动不参与重复比较，必须在源冻结后从干净目标库执行最终批次；出现增量先停止切换，另建隔离目标重演。任何插入冲突、格式异常、汇总偏差都会使整批失败。请勿手工改源记录绕过校验。
5. 切流前在独立目标运行下方仅汇总 SQL，核对新插入、已存在、激活、未验证、封禁、原角色、收藏去重数和关联偏差。服务端只输出汇总。旧头像、预警、公式与其他表尚未迁入，不得删除源对象。源库保持可恢复。失败时保持旧路由；已切流则先暂停新写入，保留新库用于差异核对，按授权切回旧服务。切回后需重新登录，禁止直接覆盖任一侧新增数据。
6. 若历史源不可恢复并获准使用空库，独立建新库跑同一迁移。保留旧库；验证发信及回调后才开放注册。后续找回老库时只按可信旧身份关联，邮箱冲突进入人工核验。

```sql
SELECT a.state,l.confirmed,l.source_role,count(*)
FROM jkc_identity.legacy l JOIN jkc_identity.accounts a ON a.id=l.account_id
GROUP BY 1,2,3;
WITH expected AS (
 SELECT account_id, f->>'fund_code' AS fund_code FROM jkc_identity.legacy,
 LATERAL jsonb_array_elements((snapshot->'fund_favorites') || (snapshot->'user_watchlist')) f
 GROUP BY 1,2
), actual AS (
 SELECT account_id,fund_code FROM jkc_identity.watchlist JOIN jkc_identity.legacy USING(account_id)
)
SELECT count(*) FILTER(WHERE e.account_id IS NULL OR a.account_id IS NULL) AS differences,
 count(e.account_id) AS expected_count,count(a.account_id) AS actual_count,
 count(DISTINCT a.account_id) AS owners
FROM expected e FULL JOIN actual a USING(account_id,fund_code);
```

## 邮件、头像和隔离验证

默认禁用注册和所有出站。JKC_ALLOW_REGISTRATION=1 只登记待验证申请，由受信侧通过 VerificationMail 适配 DirectMail。发送端应使用一次性令牌并避免 URL 查询和访问日志，消费时 POST JSON，验证/重置令牌 15 分钟过期。已验证账户可走 deliver_recovery，pending 必须独立核验旧 UUID 才可通过 verified_recovery。登录、发信与申请还需网关限频和队列清理。调试版 local-test 仅供本机合成联调，发布版未编译该枚举入口。PrivateAvatars 仅按用户 UUID 与随机对象 UUID 访问私有对象，PNG 限 32 KiB、512×512，解码重编码。未配置 OSS 返回 503。官方 SDK 适配见下文。未实发、未连接云端。

在本机临时 PostgreSQL 监听 127.0.0.1:55433，创建空白 jkc_identity_test，仅限合成数据、postgres 有建库权限。运行 cargo test -p jkc-identity -- --include-ignored --test-threads=1。迁入测试自动创建两套随机名合成库并保留到临时集群销毁。无 PostgreSQL 时只运行 cargo test -p jkc-identity。
在 02 的 Windows 本机工具链下可从 jkc-next 运行以下命令。脚本只使用 55433，若端口被占用会退出。需 Python 和 psycopg2，测试结束停止临时集群，保留带随机目录名的测试文件用于复验。

```powershell
. .\crates\server\rust-env.ps1
.\crates\identity\test-isolated.ps1 -PostgresNative "$base\postgres-bin\package\native"
```

登录后 POST /api/v1/auth/password 提交 current_password 与 password。当前密码和有效会话匹配后撤销该用户所有会话、恢复申请并返回 changed=true，需重新登录。GET /api/v1/auth/me 只显示已核准的应用角色。注册、恢复发信和真实存储需要部署侧注入，未启用自动发送。
## rc2 迁移传输、权限与回退

- 远程 PostgreSQL 只能使用受信 TLS + VerifyFull。Linux 目标启用 JKC_TRANSFER_TARGET=local-peer 时，不提供数据库口令或 PG* 环境变量。仅接受 /run/jkc-identity/.s.PGSQL.55439、本地独立 jkc_identity 库和 jkc_migrate 身份，目录禁止组写、其他用户无权限。连接后核对客户端和服务端均无网络地址、端口、数据库、登录角色与当前角色。01 需独立核验本机 HBA 仅允许 peer 和系统账户映射，拒绝 trust，确认目录和套接字所有者可信。客户端无法单凭 PostgreSQL 成功响应区分 peer 与 trust。
- JKC_TRANSFER_SOURCE=supabase-read-only 仅在 Linux 的受控一次性进程使用。root 在 /etc/jkc-transfer.project 固定一个经核实的项目标识（20 位小写字母或数字，非授权材料），文件不可为符号链接，不可组写或公开写。见 [官方专用只读 API](https://supabase.com/docs/reference/api/v1-read-only-query)，限单项目 database_read 或 OAuth database:read。授权范围需由运行平台确认，客户端不能自行证明授权上限。禁止使用广域管理授权。只接受平台注入的短时标准输入管道，拒绝终端、普通文件和环境变量携带管理授权，不将此权限交给常驻服务。关闭转储、交换、敏感日志及调试跟踪，无源端 RLS 修改。
- 只访问 api.supabase.com 官方 HTTPS，固定只读路径和 src/source.sql，不接受调用者指定 URL 或 SQL。无代理、重定向和重试。单条语句获取同一快照的最小投影及汇总，单行 JSON 数组，4 MiB 上限。忽略未验证身份的口令，不读取会话和令牌。源端不可见字段、角色不符、数据截断、空集合、重复 UUID、MFA 记录、清单或关联偏差均需停止复核。Beta 响应变化时禁止回落到普通管理 API。
- 最小授权。独立建表身份保有对象所有权；迁入身份无超管、无建库建角色、无建表、无更新删除。需目标库 CONNECT、schema USAGE、四表 INSERT、accounts(id,email) 与 legacy(account_id,snapshot,confirmed) 的 SELECT，以及执行事务级 pg_advisory_xact_lock 的权限。咨询锁只串行化本工具，不能阻止外部写入。授权窗口内先暂停新服务写入并核实使用独立干净库。无需登录态或审计表权限。结束撤权、恢复 NOLOGIN，保留旧源与审计。check 仍会在目标事务内插入并回滚，须按敏感数据控制目标 WAL 和备份。
- 0002 仅新增 account_closures 与 audit 及其索引，无旧行改写。未批准管理功能时维持默认拒绝。管理写入需要单独授权的角色变更、封禁更新、会话及恢复记录撤销、注销登记和 audit INSERT，应用不得更新或删除审计。审计仅记录成功提交的状态变更，不记录密码材料。关闭账号立即禁用访问、撤销会话、清空口令与公开资料，登记待清理对象；未执行历史数据销毁。回退只切回原服务和版本并关闭写入，保留新增表及待清理记录，禁止回滚脚本删除原始记录。
- 本机合成验证用 test-peer.sh，参数为已校验的 PostgreSQL 14 Linux txz 与 cargo test --release --bin jkc-transfer --no-run 生成的测试 ELF。仅在本机 WSL 的 unshare --mount --net 隔离命名空间运行，临时 /run 用 tmpfs、peer 仅映射测试用户、禁用 TCP。不会访问官方端点。rc1 不含该通路。

## 管理与私有适配器

- 其他模块每个请求调用 authenticate 或 require_admin，按返回的 id 限定查询。GET /api/v1/admin/users 按 UUID 游标 after 返回最多 50 条；POST /api/v1/admin/users/{id} 提交 action 和 current_password，动作 ban、unban、promote、demote、revoke 均核对操作者权限并撤销目标会话。POST /api/v1/auth/close 需 confirm=true 和 current_password。管理员自行关闭之前须由另一名管理员降权。
- cloud/adapters.ts 使用 Node 24 与固定版本 @alicloud/dm20151123、ali-oss，宿主显式提供经审查的短时 SDK 配置和发件地址。默认无客户端、无网络监听、无自动发信。宿主调用 listen 前必须预建受保护的 /run/jkc-private 目录和限制 umask，仅允许服务身份连接 adapter.sock，禁用外部代理及数据日志。收件地址、模板与对象路径受限，头像强制私有、禁止覆盖。真实发信和对象访问尚未验收。禁止在未核实地域、权限、限额、退订与清理要求前启用。
- Rust 仅 Linux 可创建 cloud::LocalSdk::connect()。JKC_PRIVATE_AVATARS=local-sdk 单独启用私有头像桥接；邮件调用 cloud::dispatch_pending 时最多处理注册与重置各 10 条，需由受控宿主显式调用，无后台任务。仅在允许注册时传入 registration=true。域外限频、邮件重试策略、真实送达和旧头像清理仍由部署方确认。本地测试从 cloud 目录运行 npm test，使用注入的内存替身，不访问真实云资源。
