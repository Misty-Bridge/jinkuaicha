# 金快查 · JinKuaicha

**LOF / ETF 基金行情与折溢价查询 · LOF and ETF Premium / Discount Tracker**

按基金代码或名称查询，比较收盘价、净值与折溢价，查看历史走势和关联标的。价格日和净值日分别展示。数据源未披露或时点不可靠时，相关指标可能缺失。

## 网页运行模式

| 构建 | 行情与分页 | 账号与自选 |
|---|---|---|
| 当前静态公开版 | 浏览器匿名直读现有公开行情接口，按板块加载后在本机搜索、筛选和排序。每页默认 20 条，可选 20、50、100、200 条。 | 本机收藏独立保存。新版账号同步、公式、预警、估算和收益测算未启用。旧站账号从同域 `/classic` 进入，需单独保留旧版静态资源和服务。 |
| 默认同源部署 | 浏览器请求同源 `/api`，服务端先全量筛选和排序再分页。默认每页 50 条，上限 100 条。 | 可用本机自选。账号同步、公式与预警依部署选项开放，估值和持仓依赖已接入的数据源。 |

仅在生产构建时设置 `JKC_PUBLIC_MARKET=1` 才生成静态公开版，使用独立的公开版协议和隐私说明。仅允许从 `https://www.jinkuaicha.com` 和 `https://jinkuaicha.com` 读取公开行情。该模式只向 `https://api.jinkuaicha.com/api/v1/funds` 及其公开详情、走势图和持仓路径发送不带登录凭据的 GET。LOF 和 ETF 每板分别请求最多 600 和 2400 条，返回不完整的板块不会作为完整榜单展示。搜索词和收藏列表留在浏览器，单只详情请求包含基金代码。

公开版默认排行排除价格过期、数据待核、明确停牌和暂停申购项。可查看参考项，收藏保留非当期和暂停项。状态未知不能当作可交易证明。

## 项目结构

|位置|用途|
|---|---|
|web|React 与 TypeScript 页面、Vite 开发代理、Pages 同源会话入口|
|crates/server|Axum、Tokio 和 SQLx 服务，按角色选择身份、完整账号、只读行情或业务模块|
|crates/market、crates/ingest|PostgreSQL 行情查询与独立采集、回放工具，见 [行情](../../../crates/market/README.md) 和 [采集](../../../crates/ingest/README.md)|
|crates/identity|[身份与迁入工具](../../../crates/identity/README.md)，邮件与头像适配器独立授权|
|crates/formula、crates/operations|[自定义公式](../../../crates/formula/README.md)、预警规则及受限诊断|
|contracts、ops、qa|[HTTP 接口](../../../contracts/api.md)、[运行配置](../../../contracts/runtime.md)、[隔离回归](../../../qa/README.md) 、[受限反代](../../../ops/rc4-origin.md) 与 [模块反代](../../../ops/next-origin.md)|

## 环境与数据

建议使用 Rust 1.101、Node.js 24、npm、PostgreSQL 14 或兼容版本。开发者需单独准备空白私有数据库，按运行配置选择需要的建表脚本和角色。仓库不附带行情数据或可登录账号。先进行离线构建与合成测试。完整 PG14 隔离验收还需具备挂载与网络命名空间的 Linux 构建机。

## 本机启动

使用 Rust 1.101、Node 24 和 PostgreSQL。以下命令从仓库根目录运行，开发服务只监听本机。未配置数据库时可检查进程，业务功能需要初始化私有测试库。

```sh
cargo test --locked -p jkc-server
cargo run --locked -p jkc-server
```

另开终端执行网页命令。开发服务器将同源 API 转发到本机 8080。

```sh
npm --prefix web ci
npm --prefix web run build
npm --prefix web run dev
```

部署前必须完成迁移核对、授权测试、行情时效检查和回退演练。采集回放及测试账号仅用于隔离环境。仓库不包含旧系统、生产数据或部署凭据。


## 一条命令验证

在独立目录准备 Rust 1.101.0、rustfmt、Node 24、npm 和 C/C++ 工具链。首次准备依赖时执行 `cargo fetch --locked` 、`cargo fetch --locked --manifest-path ops/smoke/Cargo.toml` 和 `npm --prefix web ci --ignore-scripts --no-audit --no-fund`。缓存就绪后从根目录执行以下命令。每个工作树用自己的构建输出目录，避免旧模块缓存污染新仓。

```sh
node crates/server/tools/verify.ts
```

默认离线运行 Rust 格式、工作区测试、匿名公开行情汇总测试、独立探针、服务构建、TypeScript/Vite 构建和 Pages 合成请求测试。独立浏览器检查在本机装有 Chrome 时追加 --browser。带数据库的验收另见 [QA](../../../qa/README.md)。手动工作流只绑定带 jkc-isolated 标签的独立 Linux 自托管执行器，须预装上述工具和依赖缓存，禁止挂入业务配置或云权限。无自动触发、部署和在线业务调用。

## Windows 和 Linux 构建

Windows x64 需要 Visual Studio C++ Build Tools 与 Windows SDK。可使用自己的 Rust stable MSVC 工具链。已有本机隔离工具链时在 PowerShell 执行 `. .\crates\server\rust-env.ps1`。Linux x86_64 原生使用 Ubuntu 22.04 和 build-essential。两者从根目录执行 `cargo build --release --locked -p jkc-server -p jkc-identity --bins`。脚本按普通文本导出，Linux 用 `bash crates/server/tools/verify-linux.sh <目录> identity` 调用，不依赖可执行位。Windows 交叉构建 Linux 的命令与 ELF 校验见 [运行说明](../../../contracts/runtime.md)。

默认服务包含账号和行情。独立的 `--features operations` 和 `--features formula` 需要各模块专用表与业务验收，使用示例为 `cargo run --locked -p jkc-server --features operations,formula`。开关不会自动安装数据库表或开启管理写操作。

## 隔离候选

默认同源部署经 Pages 函数处理 HttpOnly 会话。静态公开版不依赖这条会话链路。身份服务以 `cargo build --release --locked -j1 -p jkc-server --no-default-features` 单独构建，行情实例显式选择 `JKC_SERVICE_MODE=market` 并单独配置只读库。迁入程序单独执行进程保护自检，写入演练需 0003 和指定列权限。独立 Rust 探针使用 `cargo test --locked --manifest-path ops/smoke/Cargo.toml`。详见 [单站回源与回退](../../../contracts/origin.md)、[接口](../../../contracts/api.md)、[运行与回退](../../../contracts/runtime.md) 和 [权限清单](../../../ops/rc4-review.md)。


### 预警评估

默认关闭，全程仅记录规则命中，不发送通知。组合模式可显式配置 JKC_ALERT_EVALUATION=1。在具有 ingest/schema.sql 的同库环境中优先使用 ingest_alert_snapshot 的当日有效交易报价，无该视图时只评估收盘快照。modules 隔离模式仅接受显式 projection，读取经独立审核发布的 jkc_ops.fund_projection，不直连行情库，不代替投影发布任务。没有投影时无可用行情。其他隔离模式拒绝启用。

每条规则每交易日最多记录一次。上海当天行情可评估，次自然日 08:30 至 12:00 前额外接受前一天收盘，只限前日及以前已启用的规则；更早历史不补发。缺数、未命中和新命中分别统计，空值不参与比较。验收需覆盖迟到、无价、重复、盘中报价过期和盘后补录。

净值及溢价预警只认与价格同日的已确认净值。溢价必须与按收盘或当期价格和净值计算的四位小数完全一致。跨境净值滞后时不作可比判断，盘中通常只能评估有当前证据的行情字段。全市场规则先选命中项，多个命中按较新日期、代码升序确定。独立投影升级须由所有者先添加 nav_date date、nav_type text 两个可空列，仅授予 jkc_modules 这两列 SELECT 权限，重新核验 modules-ready.sql。缺少日期或类型不得用交易日猜填。只接受按来源时点发布的收盘投影，切勿投递长时间不更新的盘中数据。
