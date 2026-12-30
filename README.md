# 金快查 · JinKuaiCha

金快查是面向 LOF 和 ETF 的行情查询工具。可以按板块、代码和名称查找基金，对照成交价与已披露净值，查看折溢价、成交额、持仓和历史走势。自选、账号、公式、预警及管理功能随站点配置开放。零成交、明确停牌和行情缺失分别处理，历史价格保留原日期。

后端使用 **C++20 和 PostgreSQL 14**。根目录的默认 CMake 配置构建只读行情 HTTP 服务。网页使用 React、TypeScript、Vite。读端、采集写者、账户服务、迁入工具和邮件投递可以分别构建和验收。查询服务不启动采集、归档或邮件投递。

## 从本地验证开始

在 Linux 或 WSL2 的 Linux 文件系统中检出仓库。按[依赖表](backend/README.md)准备 GCC 11 或兼容编译器、CMake 3.22+、PostgreSQL 14、私有 Redis 测试程序和对应开发包。HTTP 库要求头文件与实际链接版本、压缩选项一致。测试使用临时服务和合成资料，运行时不安装依赖。

~~~bash
bash backend/tools/verify-offline.sh
~~~

该命令依次重建 full、market、identity，验证 HTTP、最小数据库权限、账号隔离、归档和接管条件。只核行情可追加 `market`。测试脚本使用 Bash 和 Python。旧版恢复演练保留三份历史 SQL；日常运行与上述验证不调用 Rust 工具链。

要从默认入口单独构建行情服务与本机探针，可在仓库根目录执行

~~~bash
build="$(mktemp -d)"
cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build "$build" --target jkc_server jkc_probe --parallel 1
~~~

服务仅监听回环。启动前由受控运行环境提供只读角色 `JKC_DATABASE_URL`，库中须有有效交易日、名单和历史行情。未准备数据库时先用上面的离线验证。下面两条分别在服务终端和检查终端执行，后者使用相同的构建目录。

~~~bash
JKC_ROLE=market JKC_PORT=18088 "$build/backend/jkc_server"
"$build/jkc_probe" market 18088 --boards
~~~

`--boards` 会验证 LOF、ETF 的 JSON 内容和页长。它不证明每条数据已更新，也不校验账号。更多角色及低权限启动方式见[运行说明](contracts/runtime.md)与[操作手册](ops/README.md)。

## 网页

使用 Node.js 24 和项目锁文件。默认网页从同源 `/api/v1` 读取。Vite 开发与预览将 `/api` 转发到 `127.0.0.1:8080`。可将独立行情进程的 `JKC_PORT` 设为 `8080`，或将该地址留给本地分流代理。不要把浏览器查询参数当作后端地址。

~~~bash
npm --prefix web ci --ignore-scripts --no-audit --no-fund
npm --prefix web run build
node --test qa/pages.test.ts
npm --prefix web run dev
~~~

已有 npm 缓存时给安装命令加 `--offline`。安装匹配 Playwright 浏览器后可另跑 `npm --prefix web test`。Pages 测试只使用内存替身。生产构建显式设 `JKC_PUBLIC_MARKET=1` 可输出匿名行情页，访问入口、读取目标与方法受源码白名单限制，无账号调用。默认站点模式、能力入口和会话边界见[站点路由](contracts/origin.md)。

## 目录与接口

|目录|用途|
|---|---|
|[backend](backend/README.md)|CMake、C++ 服务与离线验收，独立配置时默认 full|
|[api](backend/api) 与 [storage](backend/storage)|行情、历史、模块、PG 授权及归档修订|
|[ingest](backend/ingest) 与 [calendar](backend/calendar/README.md)|数据获取、持久化任务、接管、交易日与收盘见证|
|[identity](backend/identity)|独立身份库、会话、迁入和受控邮件|
|[web](web) 与 [页面代理](web/functions/api)|默认同源站点与可选匿名构建|
|[ops/cpp](ops/cpp)|本地构建、离线检查和回环探针|
|[research/view](research/view)|独立的合成演示页面，不参与后端启动|

[API 约定](contracts/api.md)列出参数、路由角色和空值口径。手动[回归流程](.github/workflows/verify.yml)仅测试，默认不触发部署。示例和测试数据均不能替代实际数据源授权、业务验收或切换许可。

## 兼容与历史

仓库保留 Rust 候选、历史运维样例与离线 QA，方便核对和回退。当前构建入口为根 CMake 和 `backend/`；不要将旧的导出清单、Cargo 测试结果或历史代理配置当作 C++ 发布件。兼容差距和 [旧版说明](https://github.com/Misty-Bridge/jinkuaicha/blob/526dc04b70307d70d943a310678be6ede90f94ae/README.md) 的适用范围见[迁移与回退](contracts/runtime.md)。服务切换须另做恢复验证和单写交接。

代码许可见 [LICENSE](LICENSE)。部署者需另外核实依赖许可证和行情数据使用权。
