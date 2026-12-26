# 金快查 · JinKuaicha

**LOF / ETF 基金行情与折溢价查询 · LOF and ETF Premium / Discount Tracker**

按基金代码或名称查询，比较收盘价、净值与折溢价，查看历史走势和关联标的。分页、筛选与排序在服务端完成。自选可保留在本机，启用账号后可同步本人自选与偏好。估值、持仓和收盘信息依赖已接入的数据源，日期或覆盖不足时可能缺失。账号、公式与预警等能力取决于部署选项。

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

生产网页只使用同源接口，经 Pages 函数处理 HttpOnly 会话。身份服务以 `cargo build --release --locked -j1 -p jkc-server --no-default-features` 单独构建，行情实例显式选择 `JKC_SERVICE_MODE=market` 并单独配置只读库。迁入程序单独执行进程保护自检，写入演练需 0003 和指定列权限。独立 Rust 探针使用 `cargo test --locked --manifest-path ops/smoke/Cargo.toml`。详见 [单站回源与回退](../../../contracts/origin.md)、[接口](../../../contracts/api.md)、[运行与回退](../../../contracts/runtime.md) 和 [权限清单](../../../ops/rc4-review.md)。
