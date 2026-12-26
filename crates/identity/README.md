# 金快查用户中心

Axum 0.8 + sqlx/PostgreSQL。仅在隔离环境按序手动应用 migrations/0001_identity.sql、migrations/0002_management.sql、migrations/0003_sync_mail.sql，服务不会自行建库。无库返回 503。所有登录态采用显式 Bearer、随机 256 位不透明凭证、服务端仅存摘要、24 小时有效。客户端只在内存持有，页面重载后重新登录。GET /api/v1/auth/me 可恢复仍持有凭证的会话。所有响应禁止缓存。禁止记录 Authorization、请求体、令牌、SQL 参数和错误上下文。

## 仅核对汇总

若授权仅限汇总，唯一允许的工具入口是 jkc-transfer inventory。无其他参数，独立核对版本与校验值后方可由授权运维侧执行。使用下文对应连接方式，目标仅需 CONNECT、schema USAGE 和四表各一列 SELECT（accounts.id、legacy.account_id、watchlist.account_id、settings.account_id），无需 INSERT 或凭据列权限。源只执行固定计数 SQL，返回 users、verified、profiles、favorites、owners、settings、mfa。目标以 READ ONLY 事务仅计数 users、legacy、favorites、settings。汇总接口仅解析单行非明细结构，最大 1 KiB。不会自动触发后续步骤。check 和 apply 不能用于仅汇总场景。

## 01 受控迁入流程

仅授权运行方在受控服务器执行，禁止在个人设备复制生产数据。工具为独立二进制，Web 进程无需源库权限。默认无任何自动迁入。用 cargo build --release -p jkc-identity --bin jkc-transfer 构建，二进制接受无参数的 inventory，或者 check 或 apply 和五个独立复核的非负汇总数。其他参数拒绝运行。

1. 核实授权、维护窗口、旧库只读快照和回切路径。先在新的独立目标库建表，关闭注册及用户写入。用单独只读身份限权访问 auth.users、auth.mfa_factors、public.profiles、public.fund_favorites、public.user_settings。目标迁移身份仅需下述域表权限和事务级咨询锁，应用身份不应修改 legacy。不得启用语句参数、慢查询参数、请求正文、调试转储或进程环境日志。
2. 仅由运行平台向短生命周期进程注入 JKC_TRANSFER_SOURCE 和 JKC_TRANSFER_TARGET，直接连接远程数据库时两端强制 TLS verify-full，指定匹配主机及可信 CA。禁止在命令行、文件、报告、聊天中填写连接串。不得使用线上源库做开发联调。预先按顺序独立确认用户数、已验证数、收藏行数、收藏账号数、设置行数。核对 MFA 为零、无已删除与孤立账号、邮箱和 UUID 唯一，确认旧 Auth 与 profile 的封禁及角色来源。单独确认 backend-v2.user_watchlist 是否有记录，有记录则先按 UUID 合并到 LegacyUser.user_watchlist 再批量插入，目前 CLI 仅读 Supabase，不能假设另一来源为空。
3. 先运行 jkc-transfer check USERS VERIFIED FAVORITES OWNERS SETTINGS（用当次独立汇总数字替换参数）。直连源为可重复读只读事务，管理 API 为单条只读 SQL。目标在单个事务演练后回滚。核对来源数量、profiles 覆盖、收藏归属和设置、MFA、凭据格式、冲突。源角色保存在 legacy.source_role，权限默认 user，受信管理侧核准后单独调用 set_access，保留封禁值。未验证账号只保留 pending，密码不可登录。已验证且未封禁者可延用原密码，bcrypt 核验后在签发首个会话的同一事务升级为 Argon2id，失败不改凭据。旧密码超过 bcrypt 的 72 字节限制时走核验恢复。旧会话永不迁入。
4. 隔离预迁与最终切流分开授权。已批准隔离预迁时可在业务不可读写的全新空库，按获准范围以一致性只读源快照运行同参数 apply。旧源仍是唯一权威，预迁不要求冻结旧服务，不对外放流。仅正式切流需要另行获准、冻结旧源写入、在另一空白目标重建并完成备份还原、验收和对账。中断或结果不明先 check，切勿强制覆盖。相同 UUID、来源快照、邮箱、验证标记重复导入会跳过，不写回旧密码。0003 通过独立来源版本标记比对已验证账号的旧源口令变化。既有快照没有标记时拒绝重放。必须在源冻结后从干净目标库执行最终批次；出现增量先停止切换，另建隔离目标重演。任何插入冲突、格式异常、汇总偏差都会使整批失败。请勿手工改源记录绕过校验。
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

在本机临时 PostgreSQL 监听 127.0.0.1:55433，创建空白 jkc_identity_test，仅限合成数据、postgres 有建库权限。运行 cargo test --locked --offline -p jkc-identity -- --include-ignored --test-threads=1 --skip sdk_pipe。迁入测试自动创建多套随机名合成库并保留到临时集群销毁。无 PostgreSQL 时只运行 cargo test -p jkc-identity。
在 02 的 Windows 本机工具链下可从 jkc-next 运行以下命令。脚本只使用 55433，若端口被占用会退出。使用同包 postgres.exe 的单用户模式在监听前建库，依赖需预先缓存，测试结束停止临时集群，保留带随机目录名的测试文件用于复验。

```powershell
. .\crates\server\rust-env.ps1
.\crates\identity\test-isolated.ps1 -PostgresNative "$base\postgres-bin\package\native"
```

登录后 POST /api/v1/auth/password 提交 current_password 与 password。当前密码和有效会话匹配后撤销该用户所有会话、恢复申请并返回 changed=true，需重新登录。GET /api/v1/auth/me 只显示已核准的应用角色。注册、恢复发信和真实存储需要部署侧注入，未启用自动发送。
## rc2 迁移传输、权限与回退

- 远程 PostgreSQL 只能使用受信 TLS + VerifyFull。Linux 目标启用 JKC_TRANSFER_TARGET=local-peer 时，不提供数据库口令或 PG* 环境变量。仅接受 /run/jkc-identity/.s.PGSQL.55439、本地独立 jkc_identity 库和 jkc_migrate 身份，目录禁止组写、其他用户无权限。连接后核对客户端和服务端均无网络地址、端口、数据库、登录角色与当前角色。01 需独立核验本机 HBA 仅允许 peer 和系统账户映射，拒绝 trust，确认目录和套接字所有者可信。客户端无法单凭 PostgreSQL 成功响应区分 peer 与 trust。
- JKC_TRANSFER_SOURCE=supabase-read-only 仅在 Linux 的受控一次性进程使用。root 在 /etc/jkc-transfer.project 固定一个经核实的项目标识（20 位小写字母或数字，非授权材料），文件不可为符号链接，不可组写或公开写。见 [官方专用只读 API](https://supabase.com/docs/reference/api/v1-read-only-query)，限单项目 database_read 或 OAuth database:read。授权范围需由运行平台确认，客户端不能自行证明授权上限。禁止使用广域管理授权。只接受平台注入的短时标准输入管道，拒绝终端、普通文件和环境变量携带管理授权，不将此权限交给常驻服务。关闭转储、交换、敏感日志及调试跟踪，无源端 RLS 修改。
- 只访问 api.supabase.com 官方 HTTPS，固定只读路径和 src/source.sql，不接受调用者指定 URL 或 SQL。无代理、重定向和重试。单条语句获取同一快照的最小投影及汇总，单行 JSON 数组，4 MiB 上限。忽略未验证身份的口令，不读取会话和令牌。源端不可见字段、角色不符、数据截断、空集合、重复 UUID、MFA 记录、清单或关联偏差均需停止复核。Beta 响应变化时禁止回落到普通管理 API。
- 最小授权。独立建表身份保有对象所有权；迁入身份无超管、无建库建角色、无建表、无更新删除。需目标库 CONNECT、schema USAGE、下文指定列 INSERT、accounts(id,email) 与 legacy(account_id,snapshot,confirmed,source_revision) 的 SELECT，以及执行事务级 pg_advisory_xact_lock 的权限。咨询锁只串行化本工具，不能阻止外部写入。授权窗口内先暂停新服务写入并核实使用独立干净库。无需登录态或审计表权限。结束撤权、恢复 NOLOGIN，保留旧源与审计。check 仍会在目标事务内插入并回滚，须按敏感数据控制目标 WAL 和备份。
- 0002 仅新增 account_closures 与 audit 及其索引，无旧行改写。未批准管理功能时维持默认拒绝。管理写入需要单独授权的角色变更、封禁更新、会话及恢复记录撤销、注销登记和 audit INSERT，应用不得更新或删除审计。审计仅记录成功提交的状态变更，不记录密码材料。关闭账号立即禁用访问、撤销会话、清空口令与公开资料，登记待清理对象；未执行历史数据销毁。回退只切回原服务和版本并关闭写入，保留新增表及待清理记录，禁止回滚脚本删除原始记录。
- 本机合成验证用 test-peer.sh，参数为已校验的 PostgreSQL 14 Linux txz 与 cargo test --release --bin jkc-transfer --no-run 生成的测试 ELF。仅在本机 WSL 的 unshare --mount --net 隔离命名空间运行，临时 /run 用 tmpfs、peer 仅映射测试用户、禁用 TCP。不会访问官方端点。rc1 不含该通路。

## 管理与私有适配器

- 其他模块每个请求调用 authenticate 或 require_admin，按返回的 id 限定查询。GET /api/v1/admin/users 按 UUID 游标 after 返回最多 50 条；POST /api/v1/admin/users/{id} 提交 action 和 current_password，动作 ban、unban、promote、demote、revoke 均核对操作者权限并撤销目标会话。POST /api/v1/auth/close 需 confirm=true 和 current_password。管理员自行关闭之前须由另一名管理员降权。
- cloud/adapters.ts 使用 Node 24 与固定版本 @alicloud/dm20151123、ali-oss，宿主显式提供经审查的短时 SDK 配置和发件地址。默认无客户端、无网络监听、无自动发信。宿主调用 listen 前必须预建受保护的 /run/jkc-private 目录和限制 umask，仅允许服务身份连接 adapter.sock，禁用外部代理及数据日志。收件地址、模板与对象路径受限，头像强制私有、禁止覆盖。真实发信和对象访问尚未验收。禁止在未核实地域、权限、限额、退订与清理要求前启用。
- Rust 仅 Linux 可创建 cloud::LocalSdk::connect()。JKC_PRIVATE_AVATARS=local-sdk 单独启用私有头像桥接；邮件调用 cloud::dispatch_pending 时最多处理注册与重置各 10 条，需由受控宿主显式调用，无后台任务。仅在允许注册时传入 registration=true。网关限频、真实送达和旧头像清理仍由部署方确认。本地测试从 cloud 目录运行 npm test，使用注入的内存替身，不访问真实云资源。
## 切换日复演与二次同步

0001 支持 inventory。新版 check、apply 及 LegacyUser 导入需额外应用 0003，0002 是管理和注销审计。0003 只增加 legacy.source_revision 和两张邮件申请表的 attempts、next_attempt。已存在的旧快照不凭空补标记。版本标记采用 UUID 和已验证旧源凭据版本计算，只用于比较，禁止出域或输出。未验证账号的旧口令没有迁入。变更检测与当前目标凭据独立。

| 冻结源与已迁快照比较 | 处理 |
|---|---|
| 仅新增 UUID 且邮箱无冲突 | 增量插入，已有记录不动 |
| 来源一致，目标已首登升级或编辑过自选 | 跳过，保留目标状态 |
| 已验证源口令、验证状态、角色、封禁、资料或收藏变化 | 全事务停止，包括已插入的新增行 |
| 删除、软删除、来源缺行、重复 UUID、邮箱冲突或旧标记缺失 | 拒绝覆盖和删除，隔离复核 |

正式切换步骤为先核实独立切流授权和限权窗口，冻结源端账号、自选及登录写入，同时阻止目标写入。先 inventory 复核，再在允许真实资料处理的窗口执行 check。重放受阻时在独立空库依次建表、验权并全量演练。独立核对登录、未验证拒绝、封禁、按 UUID 自选和角色审批。确认前保持原路由，正式 apply 与切流分别需要授权。若新服务尚未接收写入，可按批准恢复原路由。已有新写入时冻结两边、隔离新库、核对差异，不能直接回切导致新口令或封禁失效。原库及历史自选不自动删除。tests/flows.rs 中 supabase_transfer 使用三个合成数据库验证增量与全量重建、回到旧目标登录并读取原自选，未触碰反向代理。

## 离线 SDK 与邮件失败策略

使用 Node 24，在 cloud 下执行 npm ci --offline --ignore-scripts --no-audit --no-fund（本机须已有缓存）和 npm test。部署宿主按服务分别提供实现 getCredential() 的受限临时凭据提供器。调用 await sdkClients({mail:{sender,regionId,provider:mailProvider},storage:{region,bucket,provider:ossProvider}})，允许只注入一侧。DirectMail 使用官方 OpenAPI credential，OSS 使用临时 STS 和 refreshSTSToken，限制到所需私有桶 avatars 前缀。不可把配置或提供器放入网页、常驻 Rust 服务、源码、命令参数或日志。无提供器时不启动。真实地域、账户、发件身份与费用须另行确认。

单个邮箱注册、单个已激活账号找回的请求窗口各 30 分钟，出站按数据库条件原子领取，最多 3 次。失败立即使本次令牌不可用，重试最早分别在 1 分钟与 2 分钟后，超过上限需窗口结束重新申请。成功发出的令牌 15 分钟有效，已使用、过期或被撤销的令牌均拒绝，过期可重新申请。只登记并不代表已发信。显式调用 dispatch_pending 才处理到期任务，不自动调度。外层还需出口配额、网关全局和按来源限频。合成数据覆盖发送失败、重试、抑制重复、验证和重置过期、撤销旧会话。
## 候选角色与拒绝验证

在 Windows 下通过上述 test-isolated.ps1 建立合成空库，不需云端授权。加 -Cloud 会将 cloud 目录下的固定清单和适配代码复制到本次临时目录，使用 Node 24 和已缓存的 npm 包做离线安装，运行 SDK 测试及 Rust 到 Node 的本机命名管道测试。命名管道只在测试构建中启用，Linux 服务仍只接受受限 Unix socket。正常模式跳过 sdk_pipe，无需 Node。

各角色均独立、无继承、非对象所有者，不得建表、建库、管理角色或绕过行级策略。仅分配必要数据库 CONNECT 与 schema USAGE。以下为合成验证的分组，不是对生产账号自动授权。现有服务的实际权限由 01 核对。

| 角色 | 合成测试覆盖的访问范围 | 拒绝边界 |
|---|---|---|
| 只读盘点 | accounts.id、legacy.account_id、watchlist.account_id、settings.account_id 的 SELECT | 不读取来源版本、邮箱或凭据列，不写入 |
| 临时导入 | 盘点权限另加 accounts.email 和 legacy(snapshot,confirmed,source_revision) 的 SELECT，及下方列 INSERT | 无账户口令读取、角色修改、会话访问、更新和删除 |
| 登录服务 | accounts(id,email,nickname,password_hash,state,role,avatar_id) 的 SELECT 及 password_hash、last_login 的 UPDATE。sessions 查、插、删，watchlist 查询、按用户和代码插入、删除，settings 查询、插入及更新 prefs | 不可写角色和状态，不可注册、发信、读 legacy |
| 注册和重置测试 Web | 登录能力加登记请求、消费凭证和账号新增，精确列见 tests/flows.rs 的 separate_service_and_delivery_roles | 未批准时不启用。普通重置仅更新 active 账号的口令，不授 UPDATE(state)，pending 仍需独立受信流程 |
| 发信执行器 | accounts(id,email,state) SELECT，enrollment 与 recovery SELECT，限 digest、expires_at、attempts、next_attempt 的 UPDATE | 不能读密码、会话或自选，不能写入或启用账号，不能创建或删除申请 |

临时导入 INSERT 仅包括 accounts(id,email,nickname,state,password_hash,last_login)、legacy(account_id,source,source_role,source_status,snapshot,confirmed,source_revision)、watchlist(account_id,fund_code,added_at)、settings(account_id,prefs)。只在预迁授权窗口内允许事务写入，完成即撤销临时权限并恢复不可登录及只读默认状态。PG14 合成测试脚本 test-peer.sh 以列级权限执行。只读盘点不得直接拿到这些权限。

对外默认不放注册、重置、管理和发信。不要因接口存在而放行。只有登录服务的授权时，网关应拒绝这些请求，独立库直测即使误开注册选项也会在缺授权时返回 503。不得为解决错误扩大常驻角色权限。邮件任务仍由受控宿主在授权后显式调用，无自动任务。生产前还需验证服务角色、地域、限额、网络出口和删除策略。

## 后续完整账号模式与单批适配器

本节适用于独立构建的 accounts。已封存 rc4 受限服务不升级、不增权，注册、找回和头像等未挂载接口返回 404。两个账号服务不能共用同一前端入口。未核准资源、费用和开通范围时所有新开关保持关闭。

### 服务身份

在已准备好的隔离数据库 jkc_identity 应用 0001、0002、0003，使用独立 schema 所有者。Linux 受限目录 /run/jkc-identity（属主 PostgreSQL，0750）内只监听 55439 Unix socket，pg_hba 和 pg_ident 只允许相应系统账号 peer 映射到同名角色。拒绝 TCP 和其他映射。取消 PUBLIC 在 public 的 CREATE。两个服务角色均为 LOGIN NOINHERIT，无成员资格、建库建角色、超级用户、复制、绕过 RLS、所有者或建 schema 权限。实际 GRANT 模板见 test-cloud.sh 的 SQL 段，勿对现有生产库直接运行测试脚本。

* jkc_accounts 使用 accounts-ready.sql 检查。需要本人资料、会话、自选及设置读写、注册和重置队列申请与消费、本人注销记录及审计追加。不能写角色、删除账号、读迁入表或改审计。只在独立服务中设置 JKC_SERVICE_MODE=accounts、JKC_BIND=127.0.0.1:18086 和 DATABASE_URL=postgresql://jkc_accounts@localhost:55439/jkc_identity?host=/run/jkc-identity。按需启用 JKC_ALLOW_REGISTRATION=1、JKC_MAIL_QUEUE=enabled、JKC_PRIVATE_AVATARS=local-sdk。
* jkc_mail 仅 CONNECT、schema USAGE、accounts 的 id/email/state SELECT、enrollment 与 recovery 的 SELECT 和 digest/expires_at/attempts/next_attempt UPDATE。建议 CONNECTION LIMIT 1。禁止应用读取邮件适配器 socket。邮件工人不持有云授权，不读密码和会话。
* 两个 Node 服务分别由独立非 root 身份运行，不授数据库访问。各自创建 /run/jkc-mail 或 /run/jkc-private，服务属主、0750、专属组仅容许相应 jkc_mail 或 jkc_accounts 连接；umask 007，adapter.sock 为 0660。严禁反代适配器。服务进程不记录正文、令牌、对象路径、请求参数或 SDK 调试信息，宿主须隔离进程转储与调试权限。

### 显式启动

从工作树根离线构建，Node 24 在 identity/cloud 使用锁文件 npm ci --offline --ignore-scripts。下例仅示意在已获授权的 Linux 环境前台执行。构建产物路径按部署位置指定。

```sh
cargo build --locked --offline --release -p jkc-server --no-default-features --features accounts
cargo build --locked --offline --release -p jkc-identity --bin jkc-mail-once
```

宿主分别使用 [systemd 的 LoadCredentialEncrypted](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html) 将独立短期授权注入各自服务的 CREDENTIALS_DIRECTORY（/run/credentials/ 下真实路径，属主为服务或 root，目录 0700 或 0500）。文件名分别为 jkc-mail.json 和 jkc-avatars.json，服务 UID 所有、0400、无链接、至多 16 KiB。JSON 只接受 service（mail 或 avatars）、expiresAt（UTC ISO 时间，剩余超过 60 秒且不超过 1 小时）、accessKeyId、accessKeySecret、securityToken 五个字段。仅授权指定发件身份的单封发送或指定私有桶 avatars/ 下的 GetObject、PutObject。不要通过参数、环境、项目文件或普通落盘传递授权。服务不会自动申请或续期，临期拒绝新请求，轮换后人工重启。未检查云端授权实际有效性。

```sh
# 分别在各自受管服务的 identity 目录执行。发件身份和桶名由宿主提供。
umask 007
JKC_ADAPTER=mail JKC_REGION=cn-hangzhou JKC_MAIL_SENDER="${APPROVED_SENDER:?}" node cloud/start.ts --enable mail
# 另一独立进程
umask 007
JKC_ADAPTER=avatars JKC_REGION=oss-cn-beijing JKC_OSS_BUCKET="${PRIVATE_BUCKET:?}" node cloud/start.ts --enable avatars
```

在 jkc_mail 身份的干净环境中执行，不设置 PG*。检查通过只表示本地适配器和数据库权限可用，不证明发件域、配额、云权限或送达。仅由监管者在检查成功且获准受理新请求时，手动更新 root 所有的 /run/jkc-status/mail-ready 文件，目录与文件均禁止组或其他用户写入。60 秒后自动失效。确认与重置消费无需刷新标记。未开启注册返回 403，缺少队列能力或新申请时标记无效返回 503；申请成功返回 queued_or_ignored，不区分账号存在与否，不表示已发送。头像不可用返回 503。

```sh
JKC_MAIL_ONCE=check jkc-mail-once --check
# 仅选本次授权的用途。APPROVED_FROM 是人工核准的 UTC RFC3339 起点，距数据库当前时间不超过 30 分钟。
JKC_MAIL_ONCE=verify JKC_MAIL_SINCE="${APPROVED_FROM:?}" jkc-mail-once --send verify
JKC_MAIL_ONCE=reset JKC_MAIL_SINCE="${APPROVED_FROM:?}" jkc-mail-once --send reset
```

每次只处理一种用途、至多 10 条批次开始前申请。注册排除已有账号，找回仅限活跃账号。验证码有效 15 分钟，成功提交后不会重复领取。失败停止本批并尝试注销该码，最多三次尝试，前两次失败后需分别等待至少 1、2 分钟，再由人工重新执行。sent 只统计适配器确认的 SDK 成功响应。超时、崩溃或汇总缺失时无法断言云端是否接收，禁止盲目重放。没有定时器、自动任务或常驻投递循环。
