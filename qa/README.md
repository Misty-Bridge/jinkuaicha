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
npm.cmd --prefix qa test
~~~

逐条检查退出状态。依赖未就绪或任何命令非零均不能标为整体验收通过。qa 为独立 Cargo 工作区，迁移模块更新后也要检查 qa/Cargo.lock。若首次准备工具链，须先按两份 npm 锁文件和两份 Cargo 锁文件备齐缓存。

|单项命令（从 qa 目录）|验证范围|
|---|---|
|node --test pages.test.ts|实际 TypeScript Pages 函数。验证显式启用、授权、路径与方法、拒绝 HTML 成功响应|
|node http.ts|真实 Rust 无库、注册默认关闭、CORS 预检、授权、资料、自选、改密与封禁、107 条行情、双口径、分页、KPI、资产和持仓|
|node migration.ts|双库调用 transfer 函数。覆盖预演回滚、提交、首登、未确认与禁用、重放、来源冲突、原库再读。未运行要求 TLS 的运维 CLI|
|node browser.ts --origin|实际回环 HTTP、Service Worker、同源请求、头像 PNG 读写、缓存、上游离线与 HTML 假成功|
|node browser.ts|同源 Vite 构建，1366 和 390 宽度组合，合成响应、搜索、更新时间、估值和 HTML 异常|
|node browser.ts --live|桌面与移动均经 Pages 函数，浏览器拦截后转发本机真实 HTTP，登录、收藏、退出、切号、首屏位置、前两页及搜索|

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
