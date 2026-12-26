# 金快查

Rust 工作区提供 HTTP 服务、账号迁移工具和独立采集程序。网页使用 TypeScript 与 React。接口和本地检查见 [运行说明](contracts/runtime.md)。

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

在独立目录准备 Rust 1.101.0、rustfmt、Node 24、npm 和 C/C++ 工具链。首次准备依赖时执行 `cargo fetch --locked` 和 `npm --prefix web ci --ignore-scripts --no-audit --no-fund`。缓存就绪后从根目录执行以下命令。每个工作树用自己的构建输出目录，避免旧模块缓存污染新仓。

```sh
node crates/server/tools/verify.ts
```

默认离线运行 Rust 格式、工作区测试、服务构建、TypeScript/Vite 构建和 Pages 合成请求测试。独立浏览器检查在本机装有 Chrome 时追加 --browser。带数据库的验收另见 [QA](qa/README.md)。手动工作流只绑定带 jkc-isolated 标签的独立 Linux 自托管执行器，须预装上述工具和依赖缓存，禁止挂入业务配置或云权限。无自动触发、部署和在线业务调用。

## Windows 和 Linux 构建

Windows x64 需要 Visual Studio C++ Build Tools 与 Windows SDK。可使用自己的 Rust stable MSVC 工具链。已有本机隔离工具链时在 PowerShell 执行 `. .\crates\server\rust-env.ps1`。Linux x86_64 原生使用 Ubuntu 22.04 和 build-essential。两者从根目录执行 `cargo build --release --locked -p jkc-server -p jkc-identity --bins`。Windows 交叉构建 Linux 的命令与 ELF 校验见 [运行说明](contracts/runtime.md)。

默认服务包含账号和行情。独立的 `--features operations` 和 `--features formula` 需要各模块专用表与业务验收，使用示例为 `cargo run --locked -p jkc-server --features operations,formula`。开关不会自动安装数据库表或开启管理写操作。
