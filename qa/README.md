# 金快查独立验收

从新仓根目录运行。需要 Node 24、Edge、Rust 1.101、PostgreSQL 17 工具包（含 pgcrypto）和锁定依赖的本地缓存。Windows 下加载 crates/server/rust-env.ps1，并预装 %LOCALAPPDATA%/jkc-rust/postgres-bin/package/native/bin 下的 initdb、pg_ctl、postgres 和相邻 lib、share。测试不使用外部数据库配置。下列 PowerShell 命令在独立终端顺序执行。

~~~powershell
. .\crates\server\rust-env.ps1
$env:CARGO_TARGET_DIR = Join-Path (Get-Location) 'qa\target'
$env:CARGO_BUILD_JOBS = '1'
npm.cmd --prefix web ci --ignore-scripts --offline --no-audit --no-fund
npm.cmd --prefix qa ci --ignore-scripts --offline --no-audit --no-fund
cargo build --locked --offline -j 1 -p jkc-server
cargo build --locked --offline -j 1 --manifest-path qa\Cargo.toml
web\node_modules\.bin\tsc.cmd -p qa --pretty false
npm.cmd --prefix qa test
~~~

逐条检查退出状态。依赖未就绪或任何命令非零均不能标为整体验收通过。qa 为独立 Cargo 工作区，迁移模块更新后也要检查 qa/Cargo.lock。若首次准备工具链，须先按两份 npm 锁文件和两份 Cargo 锁文件备齐缓存。

|单项命令（从 qa 目录）|验证范围|
|---|---|
|node --test pages.test.ts|实际 TypeScript Pages 函数。验证未配置、授权、路径与方法、拒绝 HTML 假成功、同源 Cookie、失效、旧标签页、禁用与退出|
|node http.ts|真实 Rust 无库、注册默认关闭、CORS 预检、授权、资料、自选、改密与封禁、107 条行情、双口径、分页、KPI、资产和持仓。另测拆库服务无库、空库、受限角色就绪与路由边界|
|node migration.ts|双库调用 transfer 函数。覆盖预演回滚、提交、首登、未确认与禁用、重放、来源冲突、原库再读。未运行要求 TLS 的运维 CLI|
|node browser.ts --closing|两种屏宽验证显式启用的收盘后备、摘要校验、断网读取、过期、拒绝访问、实时恢复。其他模式默认关闭|
|node browser.ts --origin|实际回环 HTTP、Service Worker、同源请求、头像 PNG 读写、缓存、上游离线与 HTML 假成功|
|node browser.ts|同源 Vite 构建，1366 和 390 宽度组合，合成响应、搜索、更新时间、估值和 HTML 异常|
|node browser.ts --live|桌面与移动均经 Pages 函数，浏览器拦截后转发本机真实 HTTP，107 条游客自选 POST 与搜索、登录恢复、刷新掉线后联网恢复、退出、切号、禁用、首屏位置、前两页及搜索|

## 静态公开版专项验收

下方的 107 条样例、服务端筛选和自选 POST 属于默认同源部署。当前静态公开版在浏览器筛选、排序和分页，默认 20 条，选项为 20、50、100、200。LOF 和 ETF 分别固定请求最多 600 和 2400 条，校验整板完整性。检查默认排行排除旧价、待核和明确停牌或暂停申购项，未知状态有提示。查看参考项或本机收藏时保留相应标记，参考项不计入当期统计。收藏列表不提交到接口，单板不可用时应说明缺少哪一板。

在独立副本的仓库根运行以下 PowerShell 命令。构建与测试进程均需设置开关，否则不会注册公开版专项用例。两步均应退出 0，且须确认实际执行了用例。浏览器请求由本地静态构建和合成响应接管，不代表线上跨域、旧账号或实时数据已验收。

```powershell
$env:JKC_PUBLIC_MARKET = '1'
try {
    npm.cmd --prefix web run build
    if ($LASTEXITCODE -ne 0) { throw '公开版构建失败' }
    npm.cmd --prefix web test -- classic.spec.ts --workers=1
    if ($LASTEXITCODE -ne 0) { throw '公开版专项验收失败' }
} finally {
    Remove-Item Env:JKC_PUBLIC_MARKET -ErrorAction SilentlyContinue
}
```

恢复默认验收前请在未设该开关的环境中重新构建。

## 默认部署样例与判定

- 107 条行情中 000002 缺净值，默认展示 106 条。默认隐藏停牌和不可申购项目。列表、自选查询先做全局筛选和排序，再分页，默认 50 条，上限 100。详情和批量读取可查列表隐藏项。自选代码只进入 POST 请求体。
- 缺少方向所需费率时不估算，明确为零时仍可计算。缺持仓报告日期应保留持仓和确认净值，估值和对应时间为空。
- identity 和 market 分别使用临时集群内的独立数据库与非管理员角色。身份测试通过本机 debug 服务创建合成账号。检查空库未就绪、数据补齐后就绪、非本服务路由返回 404。这里仅覆盖本机调试版，未检查发行版 Unix 套接字和生产网络。
- 独立前端测试需先在根目录运行 npm.cmd --prefix web run build，再运行 npm.cmd --prefix web test -- --workers=1。需要 Chrome，覆盖跨标签页退出与撤销。与 QA 浏览器测试顺序执行。

## 隔离与验收边界

- 浏览器只能访问页面同一来源。Vite 在内存中构建，即使设置旧构建变量和 URL 查询参数也不允许将受信上游写入浏览器产物。Edge 阻断外部 DNS 并为非回环网络设置不可达代理。--origin 使用实际回环 HTTP 和 Service Worker，Pages 上游为内存替身。其余模式阻断 Service Worker，Playwright 拦截并只返回合成数据或转发到本次启动的 127.0.0.1 服务。http.ts 另测 Rust 跨域响应。结果不代表 Cloudflare 部署、TLS 或线上缓存已经验证。
- 运行在仅本机使用的隔离环境。PG 初始集群用 SQL_ASCII 规避非 ASCII Windows 路径初始化问题，业务测试库均为 UTF8。临时集群只监听回环，随机角色和端口，trust 仅用于合成数据。进程退出前停止并删除本次创建的临时目录。异常强停后先核实进程归属再清理，禁止将临时目录带入交付。
- 时间口径按 04。data_timestamp 表示 API 响应生成时间，trade_date 代表交易日，nav_date 代表确认净值日期，est_nav_time 代表实际估值切片时间。固定样例 15:10 估值 1.05，15:11 不纳入收盘估算，错期不作误差比较。
- 回滚检查仅验证预演未写入、来源仍可用和重放保护。正式切换还需验证新写入回放、旧应用和登录服务恢复、备份恢复演练。无真实用户、邮件发送、生产写入或生产探测。
## 额外复验

首次加载翻页回归位于 node browser.ts --early，已纳入 npm test。通过浏览器虚拟时钟在首次挂载 300 毫秒内触发翻页，检查搜索定时器执行后仍停在第二页。普通 --live 流程待初始状态稳定后再测试实际分页。

扩展模块默认不启用。要检查公式分组、版本冲突、提醒增删、开关与用户隔离，在根目录设置前述 CARGO_TARGET_DIR 后运行以下命令。

~~~powershell
cargo build --locked --offline -j 1 -p jkc-server --features formula,operations
node qa/http.ts --modules
~~~

## 首次提交前的独立目录审查

在另一份受信目录保留 audit.ts，运行 node audit.ts <新仓绝对路径> <独立导出摘要>。先在未构建的新仓核验，构建后可加 --built 跳过列明的依赖、缓存与测试输出目录。传入的摘要须由导出方独立提供。省略时只能获得本地观测值。退出 1 表示存在问题，2 表示未完成。

仅适用于尚无提交、远端和引用的首次 main 暂存快照。检查文件清单、额外路径、文件类型、磁盘字节、暂存 blob 及其他对象、树摘要、可识别敏感模式和 npm 完整性信息。Git 内部配置和凭据不作为业务文件读取。人工仍需核验清单批准范围、图片内容、样例来源和部署文档。

## 发布前补充验收

在 QA 目录运行以下命令。依赖已离线备齐，环境沿用上面的独立终端，Rust 程序为本次源码对应的 qa/target/debug/jkc-server.exe。工具目录需单独提供，包含 node_modules 下的 Wrangler 4.177.0、Miniflare 5.20261217.1、workerd 1.20261217.1。脚本不安装工具。参数可用绝对路径或相对 QA 目录的路径。

~~~powershell
node --test pages.test.ts
node browser.ts --upgrade
node chain.ts $ToolsDirectory --bench
~~~

- Pages 测试覆盖 workerd 的零长度 POST 流及退出时 Cookie 清理。公开反馈仅静态检查两页的指定仓库 Issues 链接、公开可见提示、禁贴个人信息和另行核实身份说明。不访问 GitHub，不发送反馈。
- --upgrade 在本机根作用域安装合成旧 worker，预置 jkc-pwa-v1、无关缓存和游客自选，再切换新版并退出旧页面。检查清理边界。与 --origin 的静态缓存、头像及故障检查配合使用。
- chain.ts 使用真实 Chrome、Wrangler 生成的路由、本机 HTTPS workerd、Rust HTTP 与临时 PostgreSQL。页面构建在内存中，静态资源由本机绑定返回，出站代理只转发至本次监听回环的 Rust 进程。Chrome 独立上下文仅访问回环并接受本机测试证书，不更改系统信任。Service Worker 单独在 --origin 验证。使用组合调试服务创建合成账号，不向实际来源发送请求。按页面完成同意、列表、翻页、搜索、详情、登录、自选、恢复、第二标签页、无正文退出、双标签刷新 401 和 Cookie 检查。正常退出清除临时目录。
- --bench 可选。总样本 2176，默认 LOF 可见 2174。串行轮转 5 个请求，每类先预热 3 次再取 30 次，校验状态、业务码、返回条数及目标代码。第一页和第二页各 50 条，按折溢价降序，搜索 002176，详情 000001，自选 POST 180 个代码，默认可见 179 条。p50、p95 用成功样本排序后的向上取整分位。任何失败（含预热）令验收失败。计时从浏览器发起 fetch 至读完响应体，单位毫秒，bytes 为平均解码响应体字节，body 为测试 ASCII 请求体字节。
- UI 指标为单次自动化操作至目标可见的观测值，含首屏加载、自动同意或搜索防抖。transfer、decoded 为阶段内已完成的浏览器资源计时条目增量，单位字节，分别含浏览器估算响应头与解码正文。upstream 为回环 Rust 返回正文合计，requests 为已完成的上游次数。异步详情子请求可能跨阶段。数据不用于推断公网性能。
- 合成结果不得替代线上可达性、真实数据核验、邮件与对象存储回执、独立身份服务权限测试或发布后回切演练。

## 三个独立服务联合验收

从仓库根加载 Rust 环境，在上面的 QA 目标目录内交叉构建 Linux GNU 调试版。需要 Windows、WSL Ubuntu、Chrome、Rust Linux 目标、Zig 0.14.1、经核验的本地 Windows Nginx 1.21.7，以及 @embedded-postgres/linux-x64 14.25.0-beta.19 原始离线 tgz。Nginx 与数据库工具包使用 split.ts 中的固定 SHA256 核验，不能把本地二进制或安装路径写入仓库。WSL 需提供 unshare、ip、setpriv、tar、sed、base64 和 OpenBSD nc。使用前确认 18086、18087、18088、18090 均空闲，且无其他 Nginx 进程。仅限本机隔离合成环境。下面变量分别由本地设置为离线工具目录和三个程序或归档的绝对路径。

~~~powershell
. .\crates\server\rust-env.ps1
$env:CARGO_TARGET_DIR=Join-Path (Get-Location) 'qa\target'
$env:CARGO_BUILD_JOBS='1'
$env:JKC_ZIG=$ZigBinary
$tools=Join-Path $env:CARGO_TARGET_DIR 'cross-tools'
New-Item -ItemType Directory -Path $tools -Force | Out-Null
$cc=Join-Path $tools 'jkc-cc.exe'
$ar=Join-Path $tools 'jkc-ar.exe'
rustc --edition=2021 crates/server/tools/zig.rs -o $cc
Copy-Item -LiteralPath $cc -Destination $ar -Force
$env:CC_x86_64_unknown_linux_gnu=$cc
$env:AR_x86_64_unknown_linux_gnu=$ar
$env:CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER=$cc
$env:ZIG_GLOBAL_CACHE_DIR=Join-Path $tools 'zig-cache'
cargo build --offline --locked -j 1 -p jkc-server --target x86_64-unknown-linux-gnu --features accounts,modules
node qa/chain.ts $ToolsDirectory --split $NginxBinary $PostgresArchive
node qa/chain.ts $ToolsDirectory --split $NginxBinary $PostgresArchive --phone
~~~

上述命令逐个确认退出 0。--split 使用 107 条合成行情，独立于 --bench 的 2176 条基准。Chrome 仅请求本机 HTTPS workerd，Pages 将上游发给真实 Nginx，采用 ops/next-origin.conf 的临时副本，仅改紧急日志落点。三个 Windows 回环端口通过进程管道转发 HTTP 至 Linux 私有网络。转发层按合成测试约定保留方法、路径、正文和必要请求头，串行处理，不能用来评估代理性能。Linux 在私有挂载与网络命名空间内使用临时内存文件系统，只有回环可用，PG14 只开 Unix 套接字，身份与行情分库。先以调试服务创建随机合成账号并关闭该进程，再启动独立 accounts、modules、market 服务，各有独立数据库角色。这里是同一调试构建的三种运行模式，未验生产发行物或生产环境。

联合场景仅在本次测试内启用 accounts 和 rules，检查账号与规则入口可见、头像管理关闭、资料更新、自选、公式版本、提醒创建与删除以及双标签退出。Pages 根据显式配置声明功能，不能代替服务就绪检查。管理、邮件、注册、头像及通知投递均不因此开通。默认受限身份、头像模拟、过期、断网、封禁与旧缓存迁移另由独立用例覆盖。
